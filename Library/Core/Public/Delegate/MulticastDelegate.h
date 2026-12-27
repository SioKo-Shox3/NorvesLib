#pragma once

#include "Delegate.h"
#include "../Container/PointerTypes.h"
#include "../Container/VariableArray.h"
#include "../Thread/Atomic.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace NorvesLib::Core
{

/**
 * @brief 複数の関数を登録して一括呼び出しするためのマルチキャストデリゲートクラス
 * @tparam Args 引数の型...
 *
 * 配送(Broadcast)の最中に購読を変えても次が成り立つ。
 * - 配送中に受け手を Remove・Clear しても未定義の動作にならない。外した受け手は、その配送の残りでは呼ばれない。
 * - 配送を始めた時点で登録されていて外されなかった受け手は、登録の順に 1 回ずつ呼ばれる。
 * - 配送中に Add した受け手は、その配送では呼ばれず、後から始まる配送(入れ子の配送を含む)から呼ばれる。
 * - 受け手の中から同じデリゲートの Broadcast を呼んでも(入れ子の配送)上の 3 つが成り立つ。
 *   配送中に外した項目は、一番外の配送が終わってから配列から詰める。
 * - 外した受け手の捕捉物のデストラクタから同じデリゲートを使っても、配列と件数は確定済みである。
 * 配送中のこのデリゲート自身の破棄と、配送中のデリゲートを move の元にすることは対象外(呼び出し側が局所の複製で備える)。
 */
template<typename... Args>
class MulticastDelegate
{
private:
    // マルチキャストデリゲートでは戻り値を扱わないため、内部的にはvoidを返すデリゲートを使用
    using DelegateType = Delegate<void, Args...>;

    struct Entry;
    using EntryPtr = NorvesLib::Core::Container::TUniquePtr<Entry>;
    using EntryArray = NorvesLib::Core::Container::VariableArray<EntryPtr>;

    // 登録された 1 件。配送中に配列が再確保されても呼び出し中の受け手が動かないよう、ヒープに置いて住所を固定する
    struct Entry
    {
        template<typename... CtorArgs>
        explicit Entry(CtorArgs&&... ctorArgs)
            : Callback(std::forward<CtorArgs>(ctorArgs)...)
        {
        }

        DelegateType Callback;
        // 退避した項目を追加の確保なしでつなぐ
        EntryPtr NextRetired;
        // 外された印。印の付いた項目は呼ばれず、詰め直すときに連結へ退避する
        bool bRemoved = false;
    };

    // 退避した項目を、配列と件数を確定した後に順に破棄する
    class RetiredEntries
    {
    public:
        ~RetiredEntries()
        {
            while (m_First)
            {
                auto entry = std::move(m_First);
                m_First = std::move(entry->NextRetired);
            }
        }

        void TakeAll(EntryArray& entries) noexcept
        {
            TakeIf(entries, [](const Entry&) noexcept { return true; });
            entries.clear();
        }

        void TakeRemoved(EntryArray& entries) noexcept
        {
            TakeIf(entries, [](const Entry& entry) noexcept { return entry.bRemoved; });
        }

    private:
        template<typename Predicate>
        void TakeIf(EntryArray& entries, Predicate predicate) noexcept
        {
            EntryPtr* tail = &m_First;
            for (auto& entry : entries)
            {
                if (entry && predicate(*entry))
                {
                    *tail = std::move(entry);
                    tail = &(*tail)->NextRetired;
                }
            }
        }

        EntryPtr m_First;
    };

    // 配送の深さを数え、一番外の配送の終わりに外した項目を詰める(受け手が例外を投げても走る)
    class BroadcastScope
    {
    public:
        explicit BroadcastScope(const MulticastDelegate& owner) noexcept
            : m_Owner(owner)
        {
            m_Owner.m_BroadcastDepth.FetchAdd(1, std::memory_order_relaxed);
        }

        ~BroadcastScope()
        {
            if (m_Owner.m_BroadcastDepth.FetchSub(1, std::memory_order_relaxed) == 1 && m_Owner.m_RemovedCount > 0)
            {
                m_Owner.CompactRemovedEntries();
            }
        }

        BroadcastScope(const BroadcastScope&) = delete;
        BroadcastScope& operator=(const BroadcastScope&) = delete;

    private:
        const MulticastDelegate& m_Owner;
    };

    // 登録された関数のリスト(const の Broadcast の終わりに詰めるため mutable)
    mutable EntryArray m_Entries;
    // 印の付いた項目の数(配送中でなければ 0)
    mutable std::size_t m_RemovedCount = 0;
    // 入れ子を含めた配送の深さ。配送中でない並行の Broadcast どうしを競合させないためアトミックで数える
    mutable NorvesLib::Thread::Atomic<std::uint32_t> m_BroadcastDepth{0};

public:
    /**
     * @brief デフォルトコンストラクタ
     */
    MulticastDelegate() = default;

    /**
     * @brief 複製の構築。外されていない受け手だけを登録の順に複製する
     * @param other 複製元
     */
    MulticastDelegate(const MulticastDelegate& other)
        : m_Entries(CopyLiveEntries(other))
    {
    }

    /**
     * @brief move の構築。相手の受け手を引き取り、相手を空にする
     * @param other move 元
     */
    MulticastDelegate(MulticastDelegate&& other) noexcept
        : m_Entries(std::move(other.m_Entries))
        , m_RemovedCount(std::exchange(other.m_RemovedCount, 0))
    {
        other.m_Entries.clear();
    }

    ~MulticastDelegate() = default;

    /**
     * @brief 複製の代入。配送中なら今の受け手に印を付けて残し、相手の受け手の複製を末尾へ足す
     * @param other 複製元
     * @return 自身への参照
     */
    MulticastDelegate& operator=(const MulticastDelegate& other)
    {
        if (this != &other)
        {
            EntryArray copied = CopyLiveEntries(other);
            if (IsBroadcasting())
            {
                // 先に確保しておき、印を付けた後の追加では失敗しないようにする
                m_Entries.reserve(m_Entries.size() + copied.size());
                Clear();
                for (auto& entry : copied)
                {
                    m_Entries.push_back(std::move(entry));
                }
            }
            else
            {
                // 古い受け手の破棄から入り直す前に、複製した配列と件数を確定させる
                m_Entries.swap(copied);
                m_RemovedCount = 0;
            }
        }
        return *this;
    }

    /**
     * @brief move の代入。配送中なら今の受け手に印を付けて残し、相手の受け手を末尾へ移す
     * @param other move 元(空になる)
     * @return 自身への参照
     * @note 配送中の代入は末尾への追加に確保が要り、確保に失敗すると noexcept によって終了する
     */
    MulticastDelegate& operator=(MulticastDelegate&& other) noexcept
    {
        if (this != &other)
        {
            RetiredEntries doomed;
            if (IsBroadcasting())
            {
                m_Entries.reserve(m_Entries.size() + other.GetSize());
                Clear();
                for (auto& entry : other.m_Entries)
                {
                    if (!entry->bRemoved)
                    {
                        m_Entries.push_back(std::move(entry));
                    }
                }
            }
            else
            {
                m_Entries.swap(other.m_Entries);
                m_RemovedCount = other.m_RemovedCount;
            }
            // 受け手の破棄からどちらに入り直しても、確定済みの配列と件数が見えるようにする
            doomed.TakeAll(other.m_Entries);
            other.m_RemovedCount = 0;
        }
        return *this;
    }

    /**
     * @brief デリゲートにバインドされている関数の数を取得(配送中に外した受け手は数えない)
     * @return 登録されている関数の数
     */
    size_t GetSize() const
    {
        return m_Entries.size() - m_RemovedCount;
    }

    /**
     * @brief デリゲートが空かどうか確認
     * @return 関数が一つも登録されていない場合true
     */
    bool IsEmpty() const
    {
        return GetSize() == 0;
    }

    /**
     * @brief すべての登録された関数をクリア
     *
     * 配送中は呼び出し中の受け手を破棄しないよう印だけを付け、一番外の配送の終わりに詰める。
     */
    void Clear()
    {
        if (IsBroadcasting())
        {
            for (const auto& entry : m_Entries)
            {
                if (!entry->bRemoved)
                {
                    entry->bRemoved = true;
                    ++m_RemovedCount;
                }
            }
            return;
        }
        // 受け手の破棄から入り直す前に、配列を空にして件数を確定させる
        RetiredEntries doomed;
        doomed.TakeAll(m_Entries);
        m_RemovedCount = 0;
    }
    
    /**
     * @brief 関数をデリゲートに追加
     * @param function 追加する関数ポインタ
     * @return 自身への参照
     */
    MulticastDelegate& Add(void(*function)(Args...))
    {
        m_Entries.push_back(NorvesLib::Core::Container::MakeUnique<Entry>(function));
        return *this;
    }
    
    /**
     * @brief デリゲートをマルチキャストデリゲートに追加
     * @param delegate 追加するデリゲート
     * @return 自身への参照
     */
    MulticastDelegate& Add(const DelegateType& delegate)
    {
        if (delegate.IsBound())
        {
            m_Entries.push_back(NorvesLib::Core::Container::MakeUnique<Entry>(delegate));
        }
        return *this;
    }
    
    /**
     * @brief 関数オブジェクトをデリゲートに追加
     * @tparam F 関数オブジェクトの型
     * @param functor 追加する関数オブジェクト
     * @return 自身への参照
     */
    template<typename F>
    MulticastDelegate& Add(F&& functor)
    {
        m_Entries.push_back(NorvesLib::Core::Container::MakeUnique<Entry>(std::forward<F>(functor)));
        return *this;
    }
    
    /**
     * @brief メソッドとオブジェクトをデリゲートに追加
     * @tparam T オブジェクトの型
     * @tparam Method メソッドの型
     * @param instance オブジェクトのポインタ
     * @param method メソッドのポインタ
     * @return 自身への参照
     */
    template<typename T, typename Method>
    MulticastDelegate& Add(T* instance, Method method)
    {
        m_Entries.push_back(NorvesLib::Core::Container::MakeUnique<Entry>(instance, method));
        return *this;
    }
    
    /**
     * @brief 関数をデリゲートから削除
     * @param function 削除する関数ポインタ
     * @return 自身への参照
     */
    MulticastDelegate& Remove(void(*function)(Args...))
    {
        DelegateType toRemove(function);
        RemoveDelegate(toRemove);
        return *this;
    }
    
    /**
     * @brief デリゲートをマルチキャストデリゲートから削除
     * @param delegate 削除するデリゲート
     * @return 自身への参照
     */
    MulticastDelegate& Remove(const DelegateType& delegate)
    {
        RemoveDelegate(delegate);
        return *this;
    }
    
    /**
     * @brief メソッドとオブジェクトをデリゲートから削除
     * @tparam T オブジェクトの型
     * @tparam Method メソッドの型
     * @param instance オブジェクトのポインタ
     * @param method メソッドのポインタ
     * @return 自身への参照
     */
    template<typename T, typename Method>
    MulticastDelegate& Remove(T* instance, Method method)
    {
        DelegateType toRemove(instance, method);
        RemoveDelegate(toRemove);
        return *this;
    }
    
    /**
     * @brief マルチキャストデリゲートに登録されたすべての関数を実行
     * @param args 関数に渡す引数(各受け手へ同じ値を lvalue で渡す)
     *
     * 始めた時点で登録されていた受け手を登録の順に呼ぶ。途中で外された受け手は飛ばし、途中で足された受け手は呼ばない。
     * 受け手の中から Add・Remove・Clear・Broadcast を呼んでよい。
     */
    void Broadcast(Args... args) const
    {
        BroadcastScope scope(*this);
        const std::size_t count = m_Entries.size();
        // 配送中の Add で配列が再確保されても添字は有効なので、毎回取り直す。詰めるのは一番外の配送の終わりだけ
        for (std::size_t index = 0; index < count && index < m_Entries.size(); ++index)
        {
            const Entry* entry = m_Entries[index].get();
            if (!entry->bRemoved)
            {
                entry->Callback.InvokeIfBound(args...);
            }
        }
    }
    
    /**
     * @brief マルチキャストデリゲートを関数呼び出し演算子で実行
     * @param args 関数に渡す引数
     */
    void operator()(Args... args) const
    {
        Broadcast(std::forward<Args>(args)...);
    }
    
    /**
     * @brief デリゲートを追加する演算子オーバーロード
     * @param rhs 追加するデリゲート
     * @return 自身への参照
     */
    MulticastDelegate& operator+=(const DelegateType& rhs)
    {
        return Add(rhs);
    }
    
    /**
     * @brief 関数ポインタを追加する演算子オーバーロード
     * @param rhs 追加する関数ポインタ
     * @return 自身への参照
     */
    MulticastDelegate& operator+=(void(*rhs)(Args...))
    {
        return Add(rhs);
    }
    
    /**
     * @brief デリゲートを削除する演算子オーバーロード
     * @param rhs 削除するデリゲート
     * @return 自身への参照
     */
    MulticastDelegate& operator-=(const DelegateType& rhs)
    {
        return Remove(rhs);
    }
    
    /**
     * @brief 関数ポインタを削除する演算子オーバーロード
     * @param rhs 削除する関数ポインタ
     * @return 自身への参照
     */
    MulticastDelegate& operator-=(void(*rhs)(Args...))
    {
        return Remove(rhs);
    }
    
private:
    /**
     * @brief 配送中かどうか(入れ子の配送を含む)
     */
    bool IsBroadcasting() const
    {
        return m_BroadcastDepth.Load(std::memory_order_relaxed) != 0;
    }

    /**
     * @brief デリゲートをリストから削除する内部関数
     * @param delegate 削除するデリゲート
     *
     * 一致する項目を全部外す。配送中は印だけを付け、一番外の配送の終わりに詰める。
     * 配送外でも印を先に付け、破棄から入り直す前に配列と件数を確定させる。
     */
    void RemoveDelegate(const DelegateType& delegate)
    {
        for (const auto& entry : m_Entries)
        {
            if (!entry->bRemoved && entry->Callback == delegate)
            {
                entry->bRemoved = true;
                ++m_RemovedCount;
            }
        }
        if (m_RemovedCount > 0 && !IsBroadcasting())
        {
            CompactRemovedEntries();
        }
    }

    /**
     * @brief 印の付いた項目を配列から詰める
     *
     * 受け手の破棄から入り直す前に、配列を詰めて件数を確定させる。
     */
    void CompactRemovedEntries() const noexcept
    {
        RetiredEntries doomed;
        doomed.TakeRemoved(m_Entries);
        m_Entries.erase(
            std::remove_if(m_Entries.begin(), m_Entries.end(), [](const auto& entry) noexcept {
                return !entry;
            }),
            m_Entries.end()
        );
        m_RemovedCount = 0;
    }

    /**
     * @brief 外されていない受け手を登録の順に複製する
     * @param source 複製元
     * @return 複製した項目の配列
     */
    static EntryArray CopyLiveEntries(const MulticastDelegate& source)
    {
        EntryArray copied;
        copied.reserve(source.GetSize());
        for (const auto& entry : source.m_Entries)
        {
            const Entry& sourceEntry = *entry;
            if (!sourceEntry.bRemoved)
            {
                copied.push_back(NorvesLib::Core::Container::MakeUnique<Entry>(sourceEntry.Callback));
            }
        }
        return copied;
    }
};

// マルチキャストデリゲート作成のヘルパー関数
template<typename... Args>
MulticastDelegate<Args...> MakeMulticastDelegate()
{
    return MulticastDelegate<Args...>();
}

} // namespace NorvesLib::Core
