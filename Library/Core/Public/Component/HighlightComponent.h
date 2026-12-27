// 同じ Entity のメッシュを輪郭で強調するためのタグを保持する。
#pragma once

#include "Component.h"
#include "Rendering/HighlightTag.h"

namespace NorvesLib::Core::Component
{
    class HighlightComponent : public Component
    {
        REFLECTION_CLASS(HighlightComponent, Component)

    public:
        HighlightComponent();
        explicit HighlightComponent(const FieldInitializer* initializer);
        explicit HighlightComponent(const IUnknown* sourceObject);

        void SetHighlightTag(Rendering::HighlightTag tag);
        Rendering::HighlightTag GetHighlightTag() const;

        /// 持ち主に有効なタグがなければ None を返す。
        static Rendering::HighlightTag ResolveOwnerHighlightTag(const Entity* owner);

        void BeginPlay() override;
        void EndPlay() override;
        void Enable() override;
        void OnDisabled() override;
        void OnPropertyApplied(const ClassProperty& property) override;

    protected:
        void OnEcsRowDetaching() override;
        void OnRemovingFromOwnerOutsideWorld() override;

        /// 輪郭で強調する分類。None は強調しない。同じ Entity の MeshComponent・SkinnedMeshComponent の描画に反映する。
        PROPERTY(Rendering::HighlightTag, Tag)

    private:
        void MarkOwnerMeshesDirty();
    };
}
