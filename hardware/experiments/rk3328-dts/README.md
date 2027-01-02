# Historical RK3328 DTS experiments

These source-only files were recovered during P17.0 from local experiment
directories that were not tracked by the repository. They document earlier
ST7789/SPI and CYW43455 bring-up attempts on EAIDK-310. The decompiled parent
trees contain numeric phandles and vendor formatting; they are historical
evidence, not clean maintainable kernel sources and not production DTBs.

| File | Historical experiment | SHA256 |
|---|---|---|
| `rk3328-eaidk310-st7789-test1.dts` | ST7789 on SPI test 1 | `66f0aa2ef5f4768836f71cd0c1efbc3585e8d237df673b793bf192d45be3da40` |
| `rk3328-eaidk310-st7789-test2.dts` | ST7789 on SPI test 2 | `962e3d2494c1e6a3905aaadca41d20a56c4bcf276f5f257bd55e8f9a98f5d39c` |
| `rk3328-eaidk310-st7789-test3.dts` | ST7789 on SPI test 3 | `44bcb2c7b91cccfbab0bf5e60058bb9b17c3d3a9ef212b7f89eda3da8e576a73` |
| `rk3328-eaidk310-wifi-test1.dts` | early Wi-Fi bring-up test 1 | `e61200f65763ba91ae35f8780d0a8c173c1898ec3ffdd4f2769811b2974621a1` |
| `rk3328-eaidk310-wifi-test2.dts` | early Wi-Fi bring-up test 2 | `e598c0fd3e02f8cff1f021a7e60344fd82edd72492b0983d47d7ca4b7c6a5184` |

No production wiring, pin voltage or GPIO safety conclusion should be inferred
from a test filename alone. The P17 GPIO/SPI/I²C/PWM work must independently
confirm connector pins, mux, voltage domain and conflicts against a matching
board schematic or measured hardware before exposing a pin to users.

The Wi-Fi snapshots record past experiments only. The CYW43455 hardware fault
and the supported production Wi-Fi configuration are unchanged.
