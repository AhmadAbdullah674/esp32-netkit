# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""The server's side of a WebSocket after its handshake, for the test servers.

test_server.py runs it on a TCP or TLS connection, h2_server.py on a stream
of an HTTP/2 connection: the bytes are the same.

Every message is echoed with its type, except these texts:
  ping-me     the server sends a ping "abc"; after the matching pong, the text "pong-ok"
  fragments   the server sends "fragmented" as three fragments with a ping in between
  big:N       the server sends N pattern bytes as one binary message
  empty       the server sends an empty binary message
  proto       the server sends the subprotocol agreed in the handshake
  quiet       from now on messages are counted, not echoed, until the text
              "count", which is answered with "N bytes"
  close-me    the server closes with code 4001
  drop        the server ends the connection (or stream) without a goodbye
Frames from the client must be masked, as the protocol demands.
"""
import struct


def pattern(size, start=0):
    """The test pattern, the same as live_pattern() on the board."""
    return bytes((i * 7 + (i >> 8)) & 0xFF for i in range(start, start + size))


def frame(opcode, payload=b'', fin=True):
    head = bytes([(0x80 if fin else 0) | opcode])
    if len(payload) < 126:
        head += bytes([len(payload)])
    elif len(payload) <= 0xFFFF:
        head += bytes([126]) + struct.pack('>H', len(payload))
    else:
        head += bytes([127]) + struct.pack('>Q', len(payload))
    return head + payload


def unmask(data, mask):
    """XOR with the four mask bytes, repeated. One big number is much faster than a loop."""
    repeated = (mask * (len(data) // 4 + 1))[:len(data)]
    return (int.from_bytes(data, 'big') ^ int.from_bytes(repeated, 'big')).to_bytes(len(data), 'big')


def read_frame(read):
    """Returns (fin, opcode, payload). Raises EOFError when the connection
    ends, ValueError on a protocol error."""
    def exactly(n):
        data = read(n) if n else b''
        if len(data) < n:
            raise EOFError
        return data

    head = exactly(2)
    fin, opcode, size = bool(head[0] & 0x80), head[0] & 0x0F, head[1] & 0x7F
    if head[0] & 0x70:
        raise ValueError('reserved bits set')
    if not head[1] & 0x80:
        raise ValueError('client frame is not masked')
    if size == 126:
        size = struct.unpack('>H', exactly(2))[0]
    elif size == 127:
        size = struct.unpack('>Q', exactly(8))[0]
    mask = exactly(4)
    return fin, opcode, unmask(exactly(size), mask)


def run(read, send, protocol='', log=print):
    """Serve one WebSocket until it ends. read(n) returns n bytes, or fewer
    at the end of the connection; send(data) sends all of data."""
    message, message_type = b'', 0
    counted = None      # after "quiet": the bytes received since
    try:
        while True:
            fin, opcode, data = read_frame(read)
            if opcode == 0x8:                                   # close: answer and end
                send(frame(0x8, data[:2]))
                return
            if opcode == 0x9:                                   # ping
                send(frame(0xA, data))
                continue
            if opcode == 0xA:                                   # pong
                if data == b'abc':
                    send(frame(0x1, b'pong-ok'))
                continue
            if opcode in (0x1, 0x2):
                message, message_type = data, opcode
            elif opcode == 0x0:
                message += data
            else:
                raise ValueError(f'unknown opcode {opcode}')
            if not fin:
                continue

            text = message.decode(errors='replace') if message_type == 0x1 else None
            if counted is not None and text == 'count':
                send(frame(0x1, f'{counted} bytes'.encode()))
                counted = None
            elif counted is not None:
                counted += len(message)
            elif text == 'quiet':
                counted = 0
            elif text == 'ping-me':
                send(frame(0x9, b'abc'))
            elif text == 'fragments':
                send(frame(0x1, b'frag', fin=False) + frame(0x9, b'mid') +
                     frame(0x0, b'men', fin=False) + frame(0x0, b'ted'))
            elif text is not None and text.startswith('big:'):
                send(frame(0x2, pattern(int(text[4:]))))
            elif text == 'empty':
                send(frame(0x2))
            elif text == 'proto':
                send(frame(0x1, protocol.encode()))
            elif text == 'close-me':
                send(frame(0x8, struct.pack('>H', 4001)))
            elif text == 'drop':
                return
            else:
                send(frame(message_type, message))
    except EOFError:
        pass
    except ValueError as e:
        log(f'websocket protocol error: {e}')
        send(frame(0x8, struct.pack('>H', 1002)))
