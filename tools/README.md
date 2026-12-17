# tools

## build.sh

Збірка прошивки з номером збірки (див. [firmware/README.md](../firmware/README.md#назва-прошивки)):

    ./tools/build.sh <папка_збірки>

`ESP32 Dev Module`, `PartitionScheme=min_spiffs`, ядро esp32 3.3.13 (arduino-cli). Додає `-DFW_BUILD="РРРРММДД-ГГХХ-<коміт>[-dirty]"`
і кладе `dmrv_logger_<версія>_<номер>.bin` для оновлення через веб. Додаткові параметри передаються arduino-cli.

## work_map_crc.py

CRC-32 робочої карти з таблиці `dmrv_map_work.csv` (також Excel з `;` і десятковою комою) — те саме число, що плата
показує на сторінці карти й пише в кожен лог як `# work_map_crc32=…`.

    python3 tools/work_map_crc.py dmrv_map_work.csv

## Програми на ПК

`tools/pc` і `tools/pc_studio` — у власних гілках і PR (чат програми), протокол — у [firmware/README.md](../firmware/README.md#програма-на-пк).
