# Copyright 2026 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.
"""Example of using a Python status enum generated from TOML."""

import unittest

# DOCSTAG: [error-handling-sensor-py]
# Generated from pw_status/examples/sensor_status.toml.
from pw_status.examples.sensor_status import SensorStatus

# DOCSTAG: [error-handling-sensor-py]


class SensorStatusExampleTest(unittest.TestCase):
    """Tests the generated Python SensorStatus enum."""

    def test_status_usage(self) -> None:
        # DOCSTAG: [error-handling-sensor-py-usage]
        status = SensorStatus.CRC_MISMATCH
        self.assertFalse(status.ok())
        self.assertTrue(SensorStatus.OK.ok())
        self.assertEqual(str(status), "CRC_MISMATCH")  # Matches C++ .str()
        self.assertTrue(SensorStatus.is_valid(2))
        self.assertFalse(SensorStatus.is_valid(99))
        # DOCSTAG: [error-handling-sensor-py-usage]


if __name__ == "__main__":
    unittest.main()
