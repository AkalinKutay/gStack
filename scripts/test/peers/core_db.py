#!/usr/bin/env python3
"""Database steps of the core network checks (check_peers.sh); MongoDB is on 127.0.0.1:27017.

  core_db.py ready          waits until the server answers
  core_db.py subscriber     gives Open5GS the subscriber of UERANSIM's open5gs-ue.yaml
  core_db.py functions NF.. waits until these functions are registered at the free5GC NRF
"""

import sys
import time

from pymongo import MongoClient

TIMEOUT_S = 30
KI = "465B5CE8B199B49FAA5F0A2EE238A6BC"
OPC = "E8ED289DEBA952E4283B54E88E6183CA"


def rate(value):
    return {"value": value, "unit": 0}  # bit/s


def subscriber():
    ambr = {"downlink": rate(10**9), "uplink": rate(10**9)}
    arp = {"priority_level": 8, "pre_emption_capability": 1, "pre_emption_vulnerability": 2}
    session = {
        "name": "internet",
        "type": 3,  # IPv4v6
        "qos": {"index": 9, "arp": arp},
        "ambr": ambr,
        "pcc_rule": [],
    }
    return {
        "schema_version": 1,
        "imsi": "999700000000001",
        "msisdn": [],
        "imeisv": [],
        "slice": [{"sst": 1, "default_indicator": True, "session": [session]}],
        "security": {"k": KI, "op": None, "opc": OPC, "amf": "8000"},
        "ambr": ambr,
        "access_restriction_data": 32,
        "network_access_mode": 0,
        "subscriber_status": 0,
        "subscribed_rau_tau_timer": 12,
    }


def wait_for_functions(client, wanted):
    deadline = time.monotonic() + TIMEOUT_S
    while True:
        profiles = client["free5gc"]["NfProfile"].find({"nfStatus": "REGISTERED"})
        found = {profile["nfType"] for profile in profiles}
        if wanted <= found:
            print("registered:", " ".join(sorted(found)))
            return
        if time.monotonic() > deadline:
            raise SystemExit(f"not registered: {' '.join(sorted(wanted - found))}")
        time.sleep(0.2)


def main():
    client = MongoClient("127.0.0.1", 27017, serverSelectionTimeoutMS=TIMEOUT_S * 1000)
    command = sys.argv[1]
    if command == "ready":
        print("MongoDB", client.server_info()["version"])
    elif command == "subscriber":
        client["open5gs"]["subscribers"].insert_one(subscriber())
        print("subscriber added")
    elif command == "functions":
        wait_for_functions(client, set(sys.argv[2:]))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
