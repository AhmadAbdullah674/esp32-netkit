# 12_cpp

An app in C++ on the kit's C components. The board serves a small page that counts its visitors, and fetches the page from itself every 5 seconds.

Needs Wi-Fi credentials on the board (see `04_wifi`).

## What to look at in `main/main.cpp`

- **`extern "C" void app_main(void)`**: ESP-IDF calls this function from C, so C++ must not change its name.
- **`Mutex` and `Mutex::Lock`**: a small class around `osal_mutex_t`. The lock is given back at the end of the block, whichever way the block is left.
- **A lambda as request handler**: the kit takes plain function pointers, so the lambda must not capture anything. What it needs comes through the route's `arg`.
- **`config = {}` and then one line per field**: C++ accepts the form `{ .routes = routes }` only with the fields in the order of the structure.
- **`std::string` and `std::make_unique`** free their memory by themselves.

The build needs nothing special: the source file ends in `.cpp`, and the kit's headers have `extern "C"` guards. ESP-IDF switches C++ exceptions off by default, so when memory runs out, `std::string` and `new` end the program instead of reporting an error.

## Run

```bash
./run.sh 12_cpp            # build, flash, open the monitor
```

## Expected output

```
Press Enter within 3 s for setup (Wi-Fi and other settings)...
Open http://192.168.x.x/ in a browser
status 200: Hello from C++, visitor 1
[diag] heap free=203336 min=195940 largest_block=110592 (bytes)
status 200: Hello from C++, visitor 2
```

Each heap line is followed by a list of the tasks and their free stack. Open the address in a browser, and the board's next visit to itself gets a higher number. The whole example takes 932 KB of flash.
