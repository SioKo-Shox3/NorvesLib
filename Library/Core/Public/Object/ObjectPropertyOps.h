#pragma once

#include "Object/IClass.h"

namespace NorvesLib::Core
{
    class Object;

    int ApplyInitialValues(IUnknown *object, const FieldInitializer *initializer);
    int ApplyDefaultValues(IUnknown *object);

    /// dst のクラスが src のクラスと同じでもその派生クラスでもなければ、何もコピーせず 0 を返す。
    /// ShouldSkipPrefabRestoreProperty と同じ規則で、Entity の ObjectId と bPendingDestroy、
    /// Component の ComponentId と bBegunPlay、MeshComponent の CurrentLODLevel は dst の値を残す。
    /// 除外した欄は数えず、コピーに成功した欄の数を返す。
    int CopyEditableProperties(Object &dst, const Object &src);

} // namespace NorvesLib::Core
