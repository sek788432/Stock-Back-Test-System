"""Generate and reopen a synthetic deterministic backtest result."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--consumer", required=True, type=Path)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--producer", type=Path)
    source.add_argument("--import-directory", type=Path)
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="bte canonical exchange \u6e2c\u8a66 ") as directory:
        root = Path(directory) / "Fixture"
        if args.producer is not None:
            root.mkdir()
            subprocess.run(
                [str(args.producer.resolve()),
                 "--gtest_filter=ReplayBacktestDeterminism.sparseMultiFillFixtureMatchesFrozenFunctionalRecordsAndHash"],
                env={**os.environ, "BTE_CANONICAL_EXPORT": str(root)},
                check=True,
                timeout=60,
            )
        else:
            shutil.copytree(args.import_directory, root)

        subprocess.run(
            [str(args.consumer.resolve())],
            env={**os.environ, "BTE_CANONICAL_IMPORT": str(root)},
            check=True,
            timeout=60,
        )
        export = os.environ.get("BTE_CANONICAL_ARTIFACT")
        if args.producer is not None and export:
            destination = Path(export)
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copytree(root, destination)


if __name__ == "__main__":
    main()
