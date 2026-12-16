# tools

Скрипти для аналізу логів і калібрування (ще не додані).

## work_map_crc.py

CRC-32 of a work map table (`dmrv_map_work.csv`, also Excel `;` with decimal comma) - the same value the board shows on the map page and writes to each log as `# work_map_crc32=...`.

    python3 tools/work_map_crc.py dmrv_map_work.csv
