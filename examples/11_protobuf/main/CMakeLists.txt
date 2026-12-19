# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# Two things make an app use protobuf: "nanopb" in PRIV_REQUIRES, and a
# kit_proto() line naming its .proto files. The build then runs nanopb's
# generator on them (sensor.proto becomes sensor.pb.c and sensor.pb.h in
# build/proto/main/) and compiles the result into this component.
# Apps without these two things never run the generator.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES storage nanopb diag)
kit_proto("sensor.proto")
