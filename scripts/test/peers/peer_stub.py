#!/usr/bin/env python3
"""The other end that a test peer needs to show that it runs (check_peers.sh).

  peer_stub.py amf ADDR   waits for one NG Setup Request on SCTP port 38412
  peer_stub.py zmq PORT   radio of OAI nrUE: serves noise on PORT, reads its uplink from PORT + 1;
                          reports when 0.5 s of radio time went each way and goes on

Both end after --timeout seconds; the exit status is 0 when the peer did its part.
"""

import argparse
import array
import random
import socket
import sys
import time

IPPROTO_SCTP = 132
NG_SETUP_REQUEST = b"\x00\x15"  # initiatingMessage, id-NGSetup = 21 (TS 38.413 9.4.7)
SAMPLE_BYTES = 8  # cf32
SLOT_SAMPLES = 11520  # 0.5 ms at 23.04 MS/s
NOISE_SLOTS = 20
WANTED = 1000 * SLOT_SAMPLES  # samples in each direction


def amf(address, timeout):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM, IPPROTO_SCTP) as server:
        # Not the wildcard: SCTP would then answer from 127.0.0.1 whatever address was called.
        server.bind((address, 38412))
        server.listen()
        server.settimeout(timeout)
        print("listening", flush=True)
        association, peer = server.accept()
        with association:
            association.settimeout(timeout)
            message = association.recv(65536)
    print(f"{len(message)} bytes from {peer[0]}: {message[:8].hex()}")
    return message.startswith(NG_SETUP_REQUEST)


def zmq_radio(port, timeout):
    import zmq

    rng = random.Random(1)
    noise = [
        array.array("f", (rng.gauss(0, 0.01) for _ in range(2 * SLOT_SAMPLES))).tobytes()
        for _ in range(NOISE_SLOTS)
    ]
    context = zmq.Context()
    downlink = context.socket(zmq.REP)
    downlink.bind(f"tcp://127.0.0.1:{port}")
    uplink = context.socket(zmq.REQ)
    uplink.connect(f"tcp://127.0.0.1:{port + 1}")
    uplink.send(b"\0")
    poller = zmq.Poller()
    poller.register(downlink, zmq.POLLIN)
    poller.register(uplink, zmq.POLLIN)
    print("listening", flush=True)

    sent = received = slot = 0
    done = False
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        ready = dict(poller.poll(100))
        if downlink in ready:
            downlink.recv()
            downlink.send(noise[slot % NOISE_SLOTS])
            slot += 1
            sent += SLOT_SAMPLES
        if uplink in ready:
            received += len(uplink.recv()) // SAMPLE_BYTES
            uplink.send(b"\0")
        if not done and min(sent, received) >= WANTED:
            done = True
            print(f"both ways: DL {sent}, UL {received} samples", flush=True)
    context.destroy(linger=0)
    return done


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("--timeout", type=float, default=30)
    roles = parser.add_subparsers(dest="role", required=True)
    roles.add_parser("amf").add_argument("address")
    radio = roles.add_parser("zmq")
    radio.add_argument("port", type=int)
    args = parser.parse_args()
    try:
        if args.role == "amf":
            done = amf(args.address, args.timeout)
        else:
            done = zmq_radio(args.port, args.timeout)
    except TimeoutError:
        print("timeout")
        done = False
    return 0 if done else 1


if __name__ == "__main__":
    sys.exit(main())
