#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace NorvesLib::Core::Platform
{
    enum class FileErrorKind
    {
        None,
        InvalidPath,
        NotFound,
        SharingViolation,
        AccessDenied,
        IoError,
        VerifyMismatch,
        TooLarge
    };

    struct FileOperationResult
    {
        bool bSuccess = false;
        FileErrorKind Kind = FileErrorKind::None;
        uint32_t NativeError = 0;
        Container::String Message;
    };

    /**
     * @brief 原子的な書き込みと読み込みに使う操作。戻り値は Win32 エラーコードで、0 は成功。
     * ハンドルは CreateNew 成功時だけ取得する。Close は失敗時も所有権を消費し、再び閉じない。
     * Write は渡された全バイトを書き込み、ReadAll は成功時だけ出力を更新する。
     */
    class IFileOperations
    {
    public:
        using Handle = void*;
        virtual ~IFileOperations() = default;
        virtual uint32_t CreateNew(const Container::WideString& path, Handle& outHandle) = 0;
        virtual uint32_t Write(Handle handle, Container::Span<const uint8_t> bytes) = 0;
        virtual uint32_t Flush(Handle handle) = 0;
        virtual uint32_t Close(Handle handle) = 0;
        virtual uint32_t Replace(const Container::WideString& path, const Container::WideString& temporary,
            const Container::WideString& backup) = 0;
        virtual uint32_t MoveReplace(const Container::WideString& from, const Container::WideString& to) = 0;
        virtual uint32_t Delete(const Container::WideString& path) = 0;
        virtual uint32_t ReadAll(const Container::WideString& path, Container::VariableArray<uint8_t>& outBytes) = 0;
        virtual void Sleep(uint32_t milliseconds) = 0;
    };

    IFileOperations& GetDefaultFileOperations();

    /** @brief 同じディレクトリの一時ファイルから置換し、読み戻して内容を検証する。パスは UTF-8。 */
    FileOperationResult WriteFileAtomic(const Container::String& path, Container::Span<const uint8_t> bytes, bool bKeepBackup);
    FileOperationResult WriteFileAtomic(const Container::String& path, Container::Span<const uint8_t> bytes,
        bool bKeepBackup, IFileOperations& ops);

    /** @brief ファイル全体を読む。失敗時は出力を変更しない。パスは UTF-8。 */
    FileOperationResult ReadFileBytes(const Container::String& path, Container::VariableArray<uint8_t>& outBytes);
    FileOperationResult ReadFileBytes(const Container::String& path, Container::VariableArray<uint8_t>& outBytes, IFileOperations& ops);

    /**
     * @brief UTF-8 のパスで指定したファイル全体を読む。ファイルの大きさが maxBytes を超えた場合は、
     * 配列の確保も読み込みもせず、Kind を FileErrorKind::TooLarge にして失敗を返す。失敗時は出力を変更しない。
     */
    FileOperationResult ReadFileBytes(const Container::String& path, Container::VariableArray<uint8_t>& outBytes, size_t maxBytes);

    /** @brief ファイルのバイト数と最終更新時刻（FILETIME の 100 ns 単位）。 */
    struct FileInfo
    {
        uint64_t Size = 0;
        uint64_t LastWriteTime = 0;
    };

    struct DirectoryFile
    {
        Container::String Name;
        FileInfo Info;
    };

    /**
     * @brief ファイルの大きさと最終更新時刻を返す。シンボリックリンクなどではリンク先の情報を返す。
     * ディレクトリや存在しないファイルを指定した場合や、リンク先の情報を取得できない場合は失敗し、出力を変えない。
     */
    FileOperationResult GetFileInfo(const Container::String& path, FileInfo& outInfo);

    /**
     * @brief 直下のファイルだけを列挙する。名前はディレクトリを含まない UTF-8。
     * シンボリックリンクなどではリンク自体の情報を返す。
     * 空のディレクトリは成功し、存在しないディレクトリは NotFound で失敗する。失敗時は出力を変えない。
     */
    FileOperationResult EnumerateFiles(const Container::String& directory, Container::VariableArray<DirectoryFile>& outFiles);

    /** @brief 直下の「ファイル名.tmp-数字-数字」に一致する一時ファイルを削除し、削除数を返す。 */
    uint32_t CleanupAtomicWriteTemporaries(const Container::String& directory);
    bool FileExists(const Container::String& path);
    FileOperationResult RenameFileNoReplace(const Container::String& from, const Container::String& to);
    FileOperationResult DeleteFileIfExists(const Container::String& path);

    /**
     * @brief UTF-8 のパスを Win32 の wide の絶対パスへ変える。戻り値は Win32 のエラーコードで 0 は成功。
     * UTF-16 で MAX_PATH 未満の入力は GetFullPathNameW、長い入力は字面の正規化で絶対化する。
     * 長い入力では NUL などの予約デバイス名を写像しない。既に前置きがある長いパスはその形を保つ。
     * 通常のパスの区切りを逆斜線にそろえ、manifest の無い環境でも扱えるよう \\?\（UNC は \\?\UNC\）を付ける。
     */
    uint32_t ToNativePath(const Container::String& path, Container::WideString& outPath);

    /** @brief UTF-8 の絶対パスを返す。入力にデバイスの前置きがある場合は残す。Win32 のエラーコードを返し、0 は成功。失敗時は出力を空にする。 */
    uint32_t GetAbsolutePath(const Container::String& path, Container::String& outPath);

    /** @brief UTF-8 のパスがドライブの根または二つの区切りで始まるなら true。 */
    bool IsAbsolutePath(const Container::String& path);

    /** @brief UTF-8 のパスの末尾の要素を字面で取り除く。根と区切りの表記を保つ。 */
    Container::String GetParentPath(const Container::String& path);

    /** @brief UTF-8 のパスを字面でつなぐ。子が区切りやドライブ指定で始まる場合は子を返す。 */
    Container::String JoinPath(const Container::String& base, const Container::String& child);

    /** @brief UTF-8 のパスの余分な区切り、. と .. を字面で整理する。区切りは逆斜線か斜線を指定する。 */
    Container::String NormalizePathLexically(const Container::String& path, char separator = '\\');

    /** @brief UTF-8 のパスのファイルまたはディレクトリが存在すれば true。 */
    bool PathExists(const Container::String& path);

    /** @brief UTF-8 のパスでファイルを開く。mode は fopen で有効な ASCII の文字列（"rb" など）。失敗時は nullptr。閉じるのは fclose。 */
    std::FILE* OpenFileUtf8(const Container::String& path, const char* mode);

    /** @brief パスがディレクトリとして在れば true。 */
    bool DirectoryExists(const Container::String& path);

    /** @brief 途中のディレクトリも含めて作る。既にディレクトリとして在れば成功。 */
    FileOperationResult CreateDirectories(const Container::String& path);

    /** @brief 移動先が在れば置き換えて移す（MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH）。 */
    FileOperationResult MoveFileReplace(const Container::String& from, const Container::String& to);
} // namespace NorvesLib::Core::Platform
