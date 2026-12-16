// 指定した Entity をフレームごとに特定し、ワールド位置と回転をまとめて CSV に書く。
#include "Input/StateTraceWriter.h"
#include "Component/CameraComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include <charconv>

namespace NorvesLib::Core::Input
{
    namespace
    {
        using Container::String;
        using Container::StringView;

        String MakeCsvField(const String& selector)
        {
            if (StringView(selector).find_first_of(",\"\r\n") == StringView::npos)
            {
                return selector;
            }

            String field = "\"";
            for (char ch : selector)
            {
                if (ch == '"')
                {
                    field += '"';
                }
                field += ch;
            }
            field += '"';
            return field;
        }

        bool Matches(Entity& entity, const String& selector)
        {
            if (selector == "@active-camera")
            {
                const auto* camera = entity.GetComponent<Component::CameraComponent>();
                return camera && camera->IsEnabled() && camera->IsActiveCamera();
            }
            return *entity.getName() == selector;
        }

        Entity* FindInSubtree(Entity* entity, const String& selector)
        {
            if (!entity || entity->IsPendingDestroy())
            {
                return nullptr;
            }
            if (Matches(*entity, selector))
            {
                return entity;
            }
            for (Entity* child : entity->GetChildEntities())
            {
                if (Entity* found = FindInSubtree(child, selector))
                {
                    return found;
                }
            }
            return nullptr;
        }

        Entity* ResolveEntity(World& world, const String& selector, uint64_t& objectId)
        {
            if (objectId != 0)
            {
                Entity* cached = world.FindEntityByObjectId(objectId);
                if (cached && !cached->IsPendingDestroy() && Matches(*cached, selector))
                {
                    return cached;
                }
                objectId = 0;
            }

            for (Entity* root : world.GetRootEntities())
            {
                if (Entity* found = FindInSubtree(root, selector))
                {
                    objectId = *found->getObjectId();
                    return found;
                }
            }
            return nullptr;
        }

        void AppendFloat(String& text, float value)
        {
            // %.9g と同じ精度で、小数点はロケールにかかわらずピリオドにする。
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 9);
            text += ',';
            text.append(buffer, result.ptr - buffer);
        }
    }

    Container::VariableArray<Container::String> SplitStateTraceSelectors(Container::StringView list)
    {
        constexpr StringView whitespace = " \t\r\n\v\f";
        Container::VariableArray<String> selectors;
        while (!list.empty())
        {
            const auto comma = list.find(',');
            const auto item = list.substr(0, comma);
            const auto first = item.find_first_not_of(whitespace);
            if (first != StringView::npos)
            {
                const auto last = item.find_last_not_of(whitespace);
                selectors.emplace_back(item.substr(first, last - first + 1));
            }
            if (comma == StringView::npos)
            {
                break;
            }
            list.remove_prefix(comma + 1);
        }
        return selectors;
    }

    StateTraceWriter::~StateTraceWriter()
    {
        Close();
    }

    bool StateTraceWriter::Open(const Container::String& path, const Container::VariableArray<Container::String>& selectors,
                                Container::String& outError)
    {
        Close();
        if (path.empty())
        {
            outError = "状態を記録する CSV の出力先が指定されていません";
            return false;
        }
        if (selectors.empty())
        {
            outError = "状態を記録する Entity が指定されていません";
            return false;
        }
        if (!m_File.Create(path, outError))
        {
            return false;
        }
        if (!m_File.Write("frame,entity,found,px,py,pz,qx,qy,qz,qw\n"))
        {
            outError = "状態を記録する CSV に見出しを書き込めませんでした";
            Close();
            return false;
        }

        m_Selections.reserve(selectors.size());
        for (const auto& selector : selectors)
        {
            m_Selections.push_back({selector, MakeCsvField(selector)});
        }
        return true;
    }

    bool StateTraceWriter::IsOpen() const
    {
        return m_File.IsOpen();
    }

    void StateTraceWriter::WriteFrame(World& world, uint32_t frame)
    {
        if (!IsOpen())
        {
            return;
        }

        m_FrameText.clear();
        char number[16];
        const auto result = std::to_chars(number, number + sizeof(number), frame);
        for (auto& selection : m_Selections)
        {
            m_FrameText.append(number, result.ptr - number);
            m_FrameText += ',';
            m_FrameText += selection.CsvField;

            Entity* entity = ResolveEntity(world, selection.Selector, selection.ObjectId);
            if (!entity)
            {
                m_FrameText += ",0,,,,,,,\n";
                continue;
            }

            const auto transform = entity->GetWorldTransform();
            m_FrameText += ",1";
            AppendFloat(m_FrameText, transform.position.x);
            AppendFloat(m_FrameText, transform.position.y);
            AppendFloat(m_FrameText, transform.position.z);
            AppendFloat(m_FrameText, transform.rotation.x);
            AppendFloat(m_FrameText, transform.rotation.y);
            AppendFloat(m_FrameText, transform.rotation.z);
            AppendFloat(m_FrameText, transform.rotation.w);
            m_FrameText += '\n';
        }

        if (!m_File.Write(m_FrameText))
        {
            NORVES_LOG_ERROR("Input", "フレーム %u の状態を CSV に書き込めなかったため、記録を終了します", frame);
            Close();
        }
    }

    void StateTraceWriter::Close()
    {
        m_File.Close();
        m_Selections.clear();
        m_FrameText.clear();
    }
} // namespace NorvesLib::Core::Input
