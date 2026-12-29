// ランチャーと起動時の報告で、シーンに必要な資産の有無を同じ基準で判定する。
#pragma once

namespace Game::Scenes
{
    /// シーンの一覧に記載されたパスの資産があるかを返す。
    bool IsRequiredAssetAvailable(const char *assetPath);

    /// 資産の判定にマニフェストの読み込みを待つ必要があるかを返す。
    bool RequiresManifestForAssetCheck();
}
