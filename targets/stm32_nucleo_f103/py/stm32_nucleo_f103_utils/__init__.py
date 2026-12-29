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
"""Host flashing and test runner utilities for STM32 Nucleo-F103RB."""

from pw_probe_rs_target_utils.config import ProbeRsTargetConfig

# Extend package path so Bazel pw_py_importable_runfile modules generated under
# stm32_nucleo_f103_utils.*_runfile can be imported alongside this package.
__path__ = __import__('pkgutil').extend_path(__path__, __name__)

ST_VENDOR_ID = 0x0483
STLINK_PRODUCT_IDS = frozenset(
    {
        0x3748,  # ST-LINK/V2
        0x374B,  # ST-LINK/V2-1 (Nucleo-64 default)
        0x374E,  # ST-LINK/V3
        0x374F,  # ST-LINK/V3
        0x3752,  # ST-LINK/V2-1
        0x3753,  # ST-LINK/V3
        0x3754,  # ST-LINK/V3
    }
)

BOARD_CONFIG = ProbeRsTargetConfig(
    board_name='STM32 Nucleo-F103RB',
    probe_name='ST-LINK',
    vendor_id=ST_VENDOR_ID,
    product_ids=STLINK_PRODUCT_IDS,
    default_product_id=0x374B,
    default_chip='STM32F103RB',
    serial_flag='--stlink-serial',
    default_server_port=34174,
    bazel_server_command=(
        'bazelisk run @pigweed//targets/stm32_nucleo_f103/py:unit_test_server'
    ),
    runner_console_script='stm32_nucleo_f103_unit_test_runner',
    runner_runfile_module='stm32_nucleo_f103_utils.unit_test_runner_runfile',
    uart_port_help='ST-LINK Virtual COM Port path',
)
