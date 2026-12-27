// 実行時と同じ積分で DFG LUT を焼き、保存した表を読み戻して照合する。
#include "DfgLutBakeCli.h"

#include "Platform/PlatformFile.h"
#include "Rendering/DfgLut.h"

#include <cstdio>
#include <cstring>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Container = Core::Container;
        namespace Platform = Core::Platform;
        namespace Dfg = Core::Rendering::Detail;

        bool BakeDfgLut(const Container::String& path)
        {
            const auto parent = Platform::GetParentPath(path);
            if (!parent.empty())
            {
                const auto created = Platform::CreateDirectories(parent);
                if (!created.bSuccess)
                {
                    std::fprintf(stderr, "出力先「%s」を作成できません。%s\n", parent.c_str(), created.Message.c_str());
                    return false;
                }
            }

            Container::VariableArray<uint16_t> values(Dfg::DfgLutValueCount);
            Dfg::BuildDfgLutHalfData(values.data());

            const auto& header = Dfg::ExpectedDfgLutHeader;
            Container::VariableArray<uint8_t> bytes(Dfg::DfgLutFileBytes);
            std::memcpy(bytes.data(), &header, sizeof(header));
            std::memcpy(bytes.data() + sizeof(header), values.data(), Dfg::DfgLutPayloadBytes);
            const auto written = Platform::WriteFileAtomic(path, bytes, false);
            if (!written.bSuccess)
            {
                std::fprintf(stderr, "DFG LUT を「%s」に書き込めません。%s\n", path.c_str(), written.Message.c_str());
                return false;
            }

            Container::VariableArray<uint16_t> readBack(Dfg::DfgLutValueCount);
            Container::String reason;
            if (!Dfg::TryReadBakedDfgLut(path, readBack.data(), reason))
            {
                std::fprintf(stderr, "DFG LUT「%s」を読み戻せません。%s\n", path.c_str(), reason.c_str());
                return false;
            }
            if (readBack != values)
            {
                std::fprintf(stderr, "「%s」から読み戻した DFG LUT が計算結果と一致しません。\n", path.c_str());
                return false;
            }

            std::printf("DFG_LUT_BAKE size=%u samples=%u version=%u bytes=%zu out=%s\n",
                        header.Size, header.SampleCount, header.GeneratorVersion, bytes.size(), path.c_str());
            return true;
        }
    }

    bool RunDfgLutBakeCommand(int argc, char** argv, int& outExitCode)
    {
        if (argc < 2 || !argv || !argv[1] || std::strcmp(argv[1], "--bake-dfg-lut") != 0)
        {
            return false;
        }
        if (argc != 4 || !argv[2] || std::strcmp(argv[2], "--out") != 0 || !argv[3] || !argv[3][0])
        {
            std::fputs("使い方: AssetCook --bake-dfg-lut --out <DfgLutGgxSmith256.bin>\n", stderr);
            outExitCode = 2;
            return true;
        }

        outExitCode = 1;
        try
        {
            outExitCode = BakeDfgLut(Container::String(argv[3])) ? 0 : 1;
        }
        catch (...)
        {
            std::fputs("DFG LUT の生成を完了できませんでした。\n", stderr);
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
