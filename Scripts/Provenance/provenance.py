"""資産の生成元の記録を扱う副コマンドの入口。"""

import argparse
from pathlib import Path
import sys

from provenance_common import ProvenanceError
import provenance_normalize
import provenance_registry


class CommandParser(argparse.ArgumentParser):
    """引数の誤りを、指定された値を表示せずに知らせる。"""

    def __init__(self, **kwargs):
        super().__init__(allow_abbrev=False, add_help=False, **kwargs)
        self.add_argument("-h", "--help", action="help", help="使い方を表示します。")

    def format_help(self):
        return super().format_help().replace("usage: ", "使い方　").replace("options:", "オプション")

    def error(self, message):
        self.exit(2, f"引数が正しくありません。{self.prog} --help で使い方を確認してください。\n")


def main(argv=None) -> int:
    parser = CommandParser(description="資産の生成元の記録を扱います。")
    commands = parser.add_subparsers(required=True, title="副コマンド")
    provenance_normalize.add_parser(commands)
    provenance_registry.add_parsers(commands)
    args = parser.parse_args(argv)
    try:
        return args.run(args)
    except ProvenanceError as error:
        print(error, file=sys.stderr)
        return 1
    except OSError as error:
        location = f"{Path(error.filename).as_posix()}: " if error.filename else ""
        print(f"{location}ファイルを読み書きできません。", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
