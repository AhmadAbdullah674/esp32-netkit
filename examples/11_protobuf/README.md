# 11_protobuf

Protobuf messages on the board, with the nanopb library: a message is described once in a `.proto` file, and the build turns that into a C structure plus what is needed to turn the structure into bytes and back. The bytes are small and every other language can read them, which makes them a good format for files and for data sent over a network (gRPC, in `10_grpc`, sends exactly these bytes).

The example needs no network. At every start it decodes the reading the previous start stored in a file, prints it, and stores a new one.

## The three files that matter

`main/sensor.proto`, the message:

```proto
message Reading {
  uint32 sequence = 1;
  string sensor = 2;
  float temperature = 3;
  Unit unit = 4;
  repeated sint32 history = 5;
  bytes id = 6;
}
```

`main/sensor.options`, the largest size of every text, byte and repeated field. With a size, nanopb makes the field a plain array inside the structure, so nothing is allocated at run time:

```
demo.Reading.sensor     max_size:16
demo.Reading.history    max_count:8
demo.Reading.id         max_size:6
```

`main/CMakeLists.txt`, where the app says that it uses protobuf:

```cmake
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES storage nanopb diag)
kit_proto("sensor.proto")
```

That is the whole switch: `nanopb` in `PRIV_REQUIRES` and one `kit_proto()` line with the app's `.proto` files. `./run.sh 11_protobuf build` then runs nanopb's generator (`python nanopb_generator.py sensor.proto`) before compiling, and again whenever `sensor.proto` or `sensor.options` changes. Apps without these two things never run the generator and need neither nanopb nor its Python packages.

The generated files are `build/proto/main/sensor.pb.h` and `sensor.pb.c`. The code includes `sensor.pb.h` and gets:

```c
typedef struct _demo_Reading {
    uint32_t sequence;
    char sensor[16];
    float temperature;
    demo_Unit unit;
    pb_size_t history_count;
    int32_t history[8];
    demo_Reading_id_t id;       /* .size and .bytes[6] */
} demo_Reading;

#define demo_Reading_size 86    /* the most bytes an encoded Reading can take */
```

Names start with the package (`demo`). `pb_encode()` and `pb_decode()` take the structure together with `demo_Reading_fields`.

## Run

```bash
./run.sh 11_protobuf            # build, flash, open the monitor
```

Press the board's EN button (or Ctrl+T Ctrl+R in the monitor) to start it again and see the stored reading come back.

## Expected output

Not yet run on a board. These lines come from the same `main.c` built for the computer, with the same generated files; the structure has the same size (72 bytes) on both.

First start:

```
No stored reading yet: this is the first start
New   : #1 from "kitchen", 20.5 C, history, id 30 ae a4 01 02 03
Encoded in 24 bytes (at most 86; the C structure is 72):
  080112076b69746368656e1d0000a441320630aea4010203
Stored as demo/reading.pb. Reset the board to see it read back.
```

Third start:

```
Stored: #2 from "kitchen", 21.0 C, history 205, id 30 ae a4 01 02 03
New   : #3 from "kitchen", 21.5 C, history 205 210, id 30 ae a4 01 02 03
Encoded in 30 bytes (at most 86; the C structure is 72):
  080312076b69746368656e1d0000ac412a049a03a403320630aea4010203
Stored as demo/reading.pb. Reset the board to see it read back.
```

## Tools on the computer

```bash
./run.sh 11_protobuf proto          # only make the .pb.c/.pb.h files, and say where they are
./run.sh 11_protobuf proto some/folder/other.proto
                                    # run the generator on any .proto file; the result lands next to it
./run.sh 11_protobuf proto-decode main/sensor.proto demo.Reading 080312076b69746368656e1d0000ac412a049a03a403320630aea4010203
```

The last one shows what encoded bytes contain, for example the hex line the board printed:

```
demo.Reading, 30 bytes:
sequence: 3
sensor: "kitchen"
temperature: 21.5
history: 205
history: 210
id: "0\256\244\001\002\003"
```

These need the Python environment `.tools/kit_env`, which `./setup.sh` makes.

## Using protobuf in your own app

1. Write `main/<name>.proto`, and `main/<name>.options` with a size for every `string`, `bytes` and `repeated` field.
2. In `main/CMakeLists.txt`: add `nanopb` to `PRIV_REQUIRES` and the line `kit_proto("<name>.proto")` after `idf_component_register(...)`. Several files: `kit_proto("a.proto" "b.proto")`.
3. In the code: `#include "<name>.pb.h"`, `#include <pb_encode.h>`, `#include <pb_decode.h>`.

A field without a size in the `.options` file becomes a callback instead of an array: nanopb then calls a function of yours for the data. That saves memory for large fields and takes more code; start with sizes.

## Cost

In this build nanopb takes 7.9 KB of flash (decoding 4.4, encoding 2.6, shared 0.9), no static RAM and no heap. The description of the `Reading` message is 68 bytes, and the whole example is 186 KB. Two settings in `./run.sh 11_protobuf menuconfig`, under "Kit: protobuf (nanopb)", make nanopb smaller: leaving out the error texts, and leaving out 64-bit fields. Both together bring it to 6.7 KB.

## Things to try

- Add a field to `sensor.proto` (give it a new number), build, and start the board: the reading stored by the old program is still decoded, and the new field is 0. An old program reading new data skips the fields it does not know. That is how a protobuf format grows without breaking.
- After the board has stored more than four history values, change `max_count:8` to `max_count:4` in `sensor.options`: the stored reading no longer fits, and the board prints `The stored reading cannot be decoded: array overflow` and starts a new one.
- Send the bytes instead of storing them: `10_grpc` does that with two small messages.
