# 03_storage

Settings and files that survive a reset, using the `storage` component (LittleFS in the `app_data` flash partition, mounted at `/data`).

Each boot the app counts the boot in a setting, appends a line to `logs/boots.txt`, and prints what is stored.

## Run

```bash
./run.sh 03_storage
```

Press the EN button on the board to reset it, and watch the count rise.

## Expected output (third boot)

```
boot number 3
logs/boots.txt:
boot 1
boot 2
boot 3
folders in /data:
  kv/
  logs/
settings (kv/):
  boot_count           1 bytes
filesystem: 16 of 1920 KB used
```

The first boot after flashing a fresh board formats the partition first.

## Where things are in flash

See `boards/devkit_v1/partitions.csv`. The app occupies 2 MB from `0x10000`; `app_data` is 1.9 MB from `0x210000`.

## Things to try

- Store your own setting: `storage_kv_set("name", "value")`, read it with `storage_kv_get`.
- Use plain C file functions: `fopen(STORAGE_ROOT "/notes.txt", "w")`.
- Wipe the stored data only: `./run.sh 03_storage erase-data`.
