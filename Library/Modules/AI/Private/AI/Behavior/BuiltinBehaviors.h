// 組み込みの行動をまとめて登録する関数を宣言する。
#pragma once

namespace NorvesLib::Modules::AI
{
    class BehaviorFactoryRegistry;

    /// 同じ名前の行動がすでにあれば、その登録を残す。
    void RegisterBuiltinBehaviors(BehaviorFactoryRegistry& registry);
}
