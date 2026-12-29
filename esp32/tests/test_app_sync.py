# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Host unit tests for wireless app sync manifest parsing, diff planning, and
URL resolution (components/muse_apps/muse_apps_sync_logic.c)."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_cjson import cjson_dir, require_cjson  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
JSON = cjson_dir()


class AppSyncTest(unittest.TestCase):
    def test_sync_logic(self):
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        require_cjson(JSON)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "app_sync"
            cjson = Path(tmp) / "cjson.o"
            built = subprocess.run(
                [*cc, "-std=c11", "-w", "-c", str(JSON / "cJSON.c"), "-o", str(cjson)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)

            build = subprocess.run(
                [
                    *cc,
                    "-std=c11",
                    "-D_DEFAULT_SOURCE",
                    "-D_DARWIN_C_SOURCE",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-I",
                    str(JSON),
                    "-I",
                    str(ROOT / "components/muse_apps"),
                    str(ROOT / "tests/app_sync_harness.c"),
                    str(ROOT / "components/muse_apps/muse_apps_sync_logic.c"),
                    str(cjson),
                    "-o",
                    str(binary),
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(build.returncode, 0, build.stderr)

            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, "ok\n")


if __name__ == "__main__":
    unittest.main()
