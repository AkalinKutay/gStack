#!/usr/bin/env python3
"""Compare the stored uplink vectors with the signals of the OpenAirInterface UE transmitter.

    compare_oai.py --oai DIR            compare; DIR holds nr_pucchsim, nr_ulsim and nr_prachsim
    compare_oai.py --oai DIR --record   also write oai_evidence.json

Without --oai the directory is $GSTACK_PEERS_DIR/oai, where scripts/test/peers/fetch_peers.sh puts
the pinned commit. Without both, or without gdb, nothing is compared: the script says so and exits
with 77, which ctest reports as skipped. A directory that does not exist is a failure.

The simulators have no option that writes a transmitted PUCCH, UCI or PRACH. They run unmodified
under gdb, which stops them where they call the transmitter, sets the arguments to those of a stored
vector, lets the function run and saves the resource grid or the samples from memory. No receiver
of the simulators is involved, and no source code of theirs is used.

oai_evidence.json holds the commit and the counts of the last recorded run; a later run must reach
the same ones.
"""

import argparse
import collections
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import small_block
from common import driver, vecfile
from ofdm import modulation
from sequences import gold, zadoff_chu
from uplink import generate

URL = "https://gitlab.eurecom.fr/oai/openairinterface5g.git"
EVIDENCE = pathlib.Path(__file__).resolve().parent / "oai_evidence.json"
SKIPPED = 77
SYMBOLS = 14
FFT_SIZE = 2048  # of the programs for 106 resource blocks and 30 kHz

# compared, equal: numbers of vectors; skipped: {reason: number}; largest: difference of an element.
Outcome = collections.namedtuple("Outcome", "compared equal skipped largest")


def stored(name):
    return vecfile.read(driver.VECTORS / "uplink" / name)


def debug(program, arguments, function, commands, files, outputs):
    """Runs `commands` where the program enters `function` and returns the bytes of the outputs."""
    with tempfile.TemporaryDirectory() as directory:
        work = pathlib.Path(directory)
        for name, data in files.items():
            (work / name).write_bytes(data)
        script = ["set pagination off", "set confirm off", "set debuginfod enabled off",
                  f"break {function}", "run", "delete", *commands, "kill"]
        (work / "commands").write_text("\n".join(script) + "\n", encoding="ascii")
        result = subprocess.run(
            ["timeout", "--kill-after=5", "600", "gdb", "-q", "-batch", "-nx", "-x", "commands",
             "--args", str(program), *map(str, arguments)],
            cwd=work, capture_output=True, encoding="utf-8", errors="replace")
        missing = [name for name in outputs if not (work / name).is_file()]
        if missing:
            sys.exit(f"{program.name}: {missing[0]} was not written\n{result.stdout[-2000:]}\n"
                     f"{result.stderr[-2000:]}")
        return [(work / name).read_bytes() for name in outputs]


def dump_grid(name):
    return f"dump binary memory {name} $grid[0] ((char *)$grid[0] + {SYMBOLS * FFT_SIZE * 4})"


def complex16(raw):
    values = np.frombuffer(raw, "<i2").astype(np.float64)
    return values[0::2] + 1j * values[1::2]


def payload(bits):
    """The programs keep UCI in an integer whose bit i is the i-th UCI bit."""
    return sum(int(bit) << i for i, bit in enumerate(bits))


# --- PUCCH -----------------------------------------------------------------------------------

AMPLITUDE = 32767


def set_fields(target, fields):
    return [f"set var {target}->{key} = {value}" for key, value in fields.items()]


def pucch_fields(kind, c, symbol):
    """Arguments of the transmitter for one vector. The signal of formats 0 and 1 does not depend on
    the resource block, so their hops go to blocks 0 and 105. The program does not hop in format 2:
    every symbol is taken from a run in its own resource blocks."""
    group, sequence = {0: (0, 0), 1: (1, 0), 2: (0, 1)}[c.get("group_hopping", 0)]
    fields = {"start_symbol_index": c["start_symbol"], "nr_of_symbols": c["n_symbols"],
              "bwp_start": 0, "prb_start": 0, "prb_size": 1, "second_hop_prb": 105,
              "group_hop_flag": group, "sequence_hop_flag": sequence, "freq_hop_flag": 0}
    if kind < 2:
        fields.update(hopping_id=c["hopping_id"], freq_hop_flag=c["freq_hopping"],
                      initial_cyclic_shift=c["initial_cyclic_shift"])
    if kind == 0:
        fields.update(mcs=c["m_cs"])
    elif kind == 1:
        fields.update(time_domain_occ_idx=c["occ_index"], n_bit=len(c["bits"]),
                      payload=payload(c["bits"]))
    else:
        fields.update(prb_start=c["crb"][symbol], prb_size=c["n_rb"], rnti=c["rnti"],
                      n_bit=len(c["uci"]), payload=payload(c["uci"]),
                      data_scrambling_id=c["data_scrambling_id"],
                      dmrs_scrambling_id=c["dmrs_scrambling_id"])
    return fields


def pucch_symbol(kind, c, symbol, grid):
    """(elements of the allocated resource blocks, True if the rest of the symbol is empty)."""
    fields = pucch_fields(kind, c, symbol)
    second = fields["freq_hop_flag"] and symbol >= c["n_symbols"] // 2
    first = 12 * int(fields["second_hop_prb" if second else "prb_start"])
    row = grid[c["start_symbol"] + symbol].copy()
    elements = row[first:first + 12 * fields["prb_size"]].copy()
    row[first:first + 12 * fields["prb_size"]] = 0
    return elements / AMPLITUDE, not row.any()


def run_pucch(directory, kind, commands, outputs):
    options = {0: ["-i", 2, "-b", 2], 1: ["-i", 4, "-b", 2], 2: ["-i", 2, "-b", 8, "-q", 1]}[kind]
    return debug(directory / "nr_pucchsim",
                 ["-R", 106, "-P", kind, *options, "-B", 1, "-n", 1, "-s", 30],
                 f"nr_generate_pucch{kind}",
                 ["set $grid = txdataF", "set $parameters = frame_parms",
                  "set $pdu = (fapi_nr_ul_config_pucch_pdu *)pucch_pdu", *commands], {}, outputs)


def split(cases, reason):
    """(cases without a reason to skip them, {reason: count})."""
    reasons = {name: reason(c) for name, c in cases.items()}
    return ({name: c for name, c in cases.items() if not reasons[name]},
            dict(collections.Counter(filter(None, reasons.values()))))


def format_2_limits(c):
    """Why the program cannot send a format 2 vector. With a Polar code it takes E = 16*N_PRB for
    any number of symbols; TS 38.212 Table 6.3.1.4-1 has 16*N_symb*N_PRB."""
    if len(c["uci"]) <= 11:
        return None
    if len(c["uci"]) > 64:
        return "more than 64 UCI bits"
    return "Polar code on two symbols" if c["n_symbols"] == 2 else (
        "Polar code on 1 or 2 resource blocks" if c["n_rb"] <= 2 else None)


def compare_pucch(kind, limits=lambda c: None):
    def compare(directory):
        cases, skipped = split({name: c for name, c in stored("pucch.vec").items()
                                if name.startswith(f"f{kind}/")}, limits)
        size = SYMBOLS * FFT_SIZE * 4
        commands, outputs = [], []
        for i, c in enumerate(cases.values()):
            for run in range(c["n_symbols"] if kind == 2 else 1):
                outputs.append(f"grid{i}_{run}")
                commands += [*set_fields("$pdu", pucch_fields(kind, c, run)),
                             f"call (void)memset($grid[0], 0, {size})",
                             f"call (void)nr_generate_pucch{kind}($grid, $parameters, {AMPLITUDE}, "
                             f"{c['slot']}, $pdu)",
                             dump_grid(outputs[-1])]
        grids = {name: complex16(raw).reshape(SYMBOLS, FFT_SIZE) for name, raw in
                 zip(outputs, run_pucch(directory, kind, commands, outputs))}
        equal, largest = 0, 0.0
        for i, (name, c) in enumerate(cases.items()):
            rows, empty = zip(*(pucch_symbol(kind, c, l, grids[f"grid{i}_{l if kind == 2 else 0}"])
                                for l in range(c["n_symbols"])))
            difference = float(np.abs(np.stack(rows) - c["re"]).max())
            largest = max(largest, difference)
            if all(empty) and difference < TOLERANCE:
                equal += 1
            else:
                print(f"  {name}: difference {difference:.4f}, rest empty: {all(empty)}")
        return Outcome(len(cases), equal, skipped, largest)
    return compare


def compare_format_2_coding(directory):
    """Coded bits of format 2, small block and Polar code, for the length E of the standard."""
    def limits(c):
        if len(c["uci"]) > 64:
            return "more than 64 UCI bits"
        return "Polar code with N = 32" if len(c["uci"]) > 11 and len(c["coded"]) <= 32 else None

    cases, skipped = split({name: c for name, c in stored("pucch.vec").items() if "coded" in c},
                           limits)
    commands = ["set $bits = (unsigned long *)malloc(1024)"]
    for i, c in enumerate(cases.values()):
        # The last argument selects the rate matching to E instead of 16*N_PRB.
        commands += [f"call (void)nr_uci_encoding({payload(c['uci'])}ul, {len(c['uci'])}, 0, "
                     f"{len(c['coded'])}, 2, $bits, 1)",
                     f"dump binary memory bits{i} $bits ((char *)$bits + {len(c['coded']) // 8})"]
    raw = run_pucch(directory, 2, commands, [f"bits{i}" for i in range(len(cases))])
    equal = sum(np.array_equal(np.unpackbits(np.frombuffer(data, np.uint8), bitorder="little"),
                               c["coded"]) for data, c in zip(raw, cases.values()))
    return Outcome(len(cases), equal, skipped, 0.0)


TOLERANCE = 5e-4  # sixteen bits with amplitude 1 and some rounding in the products


# --- PUSCH -----------------------------------------------------------------------------------

PUSCH_AMPLITUDE = 256 * np.sqrt(2)  # of an element with unit power
PUSCH_TOLERANCE = 5e-3              # one step of the 16-bit grid is 0.0028
PARTS = (("harq", 3), ("csi1", 4), ("csi2", 5))


def pusch_limits(c):
    if len(c["prb"]) == 2:
        return "frequency hopping"
    if (np.diff(c["prb"][0].astype(int)) != 1).any():
        return "scattered resource blocks"
    if any(len(c.get(f"g_{part}", ())) > 1024 for part, _ in PARTS):
        return "more than 1024 coded UCI bits"
    return None


def pusch_fields(c):
    """The program has no offset between the carrier and common resource block 0: its grid starts
    there."""
    size = {part: len(c.get(part, ())) for part, _ in PARTS}
    value = {part: payload(c.get(part, ())) for part, _ in PARTS}
    return {
        "rnti": c["rnti"], "data_scrambling_id": c["data_scrambling_id"],
        "ul_dmrs_scrambling_id": c["dmrs_scrambling_id"], "scid": c["n_scid"],
        "dmrs_ports": 1 << c["dmrs_port"], "num_dmrs_cdm_grps_no_data": c["n_cdm_groups_no_data"],
        "ul_dmrs_symb_pos": c["dmrs_symbol_mask"], "start_symbol_index": c["start_symbol"],
        "nr_of_symbols": c["n_symbols"], "bwp_start": c["bwp_start"],
        "rb_start": int(c["prb"][0][0]), "rb_size": c["prb"].shape[1],
        "qam_mod_order": c["qam_order"], "ldpcBaseGraph": c["base_graph"],
        "tbslbrm": c["tbs_lbrm"], "pusch_data.tb_size": len(c["tb"]) // 8,
        "pusch_data.rv_index": c["rv"], "pusch_data.new_data_indicator": 1,
        "pusch_uci.harq_ack_bit_length": size["harq"], "pusch_uci.harq_payload": value["harq"],
        "pusch_uci.csi_payload.p1_bits": size["csi1"],
        "pusch_uci.csi_payload.part1_payload": value["csi1"],
        "pusch_uci.csi_payload.p2_bits": size["csi2"],
        "pusch_uci.csi_payload.part2_payload": value["csi2"],
        "pusch_uci.beta_offset_harq_ack": c["beta_offset_harq"],
        "pusch_uci.beta_offset_csi1": c["beta_offset_csi1"],
        "pusch_uci.beta_offset_csi2": c["beta_offset_csi2"],
        "pusch_uci.alpha_scaling": c["alpha_scaling"]}


def unreliable_elements(c):
    """Elements with the last E mod 8 bits of a Polar coded part. The Polar encoder of the program
    writes whole bytes and leaves these bits wrong; the model has them right, as the code words of
    Sionna with E = 45, 70, 127 and 1023 show (common/compare_sionna.py)."""
    result = np.zeros(c["owner"].shape, dtype=bool)
    before = c.get("owner_rate_matched", c["owner"])
    for part, owner in PARTS:
        tail = len(c.get(f"g_{part}", ())) % 8
        if len(c.get(part, ())) > 11 and tail:
            elements = np.argwhere(before == owner)[-(-(-tail // c["qam_order"])):]
            result[tuple(elements.T)] = True
    return result


def with_scrambled_csi_placeholders(c):
    """(elements, number of changed ones) as the program sends them: it resolves x and y only for
    HARQ-ACK and scrambles them like coded bits in a CSI part of 1 or 2 bits. The placeholders of
    TS 38.212 5.3.3.1 and 5.3.3.2 and the scrambling of TS 38.211 6.3.1.1 know no such exception."""
    values, qm, data = c["re"].astype(complex), c["qam_order"], c["owner"] > 1
    before, final = (c.get(name, c["owner"])[data] for name in ("owner_rate_matched", "owner"))
    sequence = gold.sequence(c["rnti"] * 2**15 + c["data_scrambling_id"], qm * len(final))
    data_values = values[c["owner"][c["owner"] > 0] > 1]
    for part, owner in PARTS[1:]:
        if len(c.get(part, ())) in (1, 2):
            coded = c[f"g_{part}"].astype(int)
            coded[coded == small_block.PLACEHOLDER_X] = 1
            y = np.flatnonzero(coded == small_block.PLACEHOLDER_Y)
            coded[y] = coded[y - 1]
            bits = coded.reshape(-1, qm) ^ sequence.reshape(-1, qm)[before == owner]
            kept = final[before == owner] == owner
            data_values[final == owner] = modulation.modulate(bits[kept].reshape(-1), qm)
    changed = np.abs(values[c["owner"][c["owner"] > 0] > 1] - data_values) > 1e-6
    values[c["owner"][c["owner"] > 0] > 1] = data_values
    return values, int(changed.sum())


def mapping_signals():
    """Signals for the placements of uci_mapping.vec, which stores owners only."""
    placements, skipped = split(stored("uci_mapping.vec"), lambda c: (
        "frequency hopping" if c["freq_hopping"] else
        "no element left for UL-SCH" if not c["n_ul_sch"] else None))
    out = vecfile.VectorFile("")
    for name, grant, sizes in generate.mapping_grants():
        if name in placements:
            generate.add_pusch(out, name, grant, sizes)
    with tempfile.TemporaryDirectory() as directory:
        path = pathlib.Path(directory) / "signals.vec"
        out.write(path)
        signals = vecfile.read(path)
    for name, c in signals.items():
        owner = c["owner"][:c["n_symbols"], :12 * c["prb"].shape[1]]
        # uci_mapping.vec marks every element without data in a DM-RS symbol as DM-RS.
        if not np.array_equal(np.maximum(owner, 1), placements[name]["owner"]):
            sys.exit(f"{name}: placement differs from uci_mapping.vec")
    return signals, skipped


def compare_pusch(load):
    def compare(directory):
        cases, skipped = load()
        cases, more = split(cases, pusch_limits)
        skipped = {**skipped, **more}
        size = SYMBOLS * FFT_SIZE * 4
        commands = ["set $ue = UE", "set $frame = frame", "set $data = phy_data",
                    "set $grid = txdataF", "set $used = was_symbol_used",
                    "set $pdu = &phy_data->ulsch.pusch_pdu", "set $status = phy_data->ulsch.status",
                    "set $process = &UE->ul_harq_processes[$pdu->pusch_data.harq_process_id]"]
        files = {}
        for i, c in enumerate(cases.values()):
            files[f"tb{i}"] = np.packbits(c["tb"]).tobytes()
            commands += [*set_fields("$pdu", pusch_fields(c)),
                         "set var $data->ulsch.status = $status",
                         f"restore tb{i} binary $process->payload_AB",
                         # The program clears whole bytes of the filler bits; the others keep the
                         # value of the previous call. In a new process they are zero.
                         *(f"call (void)memset($process->c[{r}], 0, 1056)"
                           for r in range(c["code_blocks"])),
                         f"call (void)memset($grid[0], 0, {size})",
                         f"call (void)nr_ue_ulsch_procedures($ue, $frame, {c['slot']}, $data, "
                         "$grid, $used)", dump_grid(f"grid{i}")]
        raw = debug(directory / "nr_ulsim",
                    ["-n", 1, "-s", 40, "-R", 106, "-r", 106, "-b", 14, "-m", 27, "-U", "0,1,1,2"],
                    "nr_ue_ulsch_procedures", commands, files,
                    [f"grid{i}" for i in range(len(cases))])
        equal, largest, excluded, replaced = 0, 0.0, 0, 0
        for (name, c), data in zip(cases.items(), raw):
            expected = np.zeros((SYMBOLS, FFT_SIZE), dtype=complex)
            first, width = 12 * c["offset_to_carrier"], c["owner"].shape[1]
            values, count = with_scrambled_csi_placeholders(c)
            expected[:, first:first + width][c["owner"] > 0] = values
            replaced += count
            difference = np.abs(complex16(data).reshape(SYMBOLS, FFT_SIZE) / PUSCH_AMPLITUDE
                                - expected)
            unreliable = unreliable_elements(c)
            excluded += int(unreliable.sum())
            difference[:, first:first + width][unreliable] = 0
            largest = max(largest, float(difference.max()))
            if difference.max() < PUSCH_TOLERANCE:
                equal += 1
            else:
                wrong = difference[:, first:first + width] >= PUSCH_TOLERANCE
                counts = np.bincount(c["owner"][wrong], minlength=6).tolist()
                print(f"  {name}: difference {difference.max():.4f}, elements by owner {counts}")
        for reason, count in (("last E mod 8 bits of a Polar code", excluded),
                              ("placeholders of 1 or 2 CSI bits", replaced)):
            if count:
                skipped[f"elements: {reason}"] = count
        return Outcome(len(cases), equal, skipped, largest)
    return compare


# --- PRACH -----------------------------------------------------------------------------------

PRACH_AMPLITUDE = 8192   # argument of the transmitter; larger values saturate its inverse DFT
PRACH_TOLERANCE = 0.01   # of the RMS value of the samples: fixed-point inverse DFT


def compare_prach(directory):
    """Samples of the whole preamble up to one positive factor, and nothing else in the slot. The
    program divides the sequence by its element y_u(0), which turns every root by another phase."""
    cases = {name: c for name, c in stored("prach.vec").items() if "samples" in c}
    equal, largest = 0, 0.0
    for name, c in cases.items():
        # The program has one offset between the carrier and the PRACH.
        offset = (c["bwp_start"] - c["offset_to_carrier"] + c["freq_start_rb"]
                  + 12 * c["fd_occasion"])
        length = c["sample_rate_hz"] // 2000
        raw, = debug(directory / "nr_prachsim",
                     ["-a", "-n", 1, "-s", 30, "-R", c["carrier_n_rb"], "-E", "-c",
                      c["config_index"], "-L", c["root_sequence_index"], "-Z", c["zcz_config"],
                      "-p", c["preamble_index"], "-r", offset],
                     "generate_nr_prach",
                     ["set $samples = txData[0]", f"set var tx_amp = {PRACH_AMPLITUDE}",
                      "set var ue->prach_vars[gNB_id]->prach_pdu.prach_start_symbol = "
                      f"{c['start_symbol']}", "finish",
                      f"dump binary memory samples $samples ($samples + {length})"],
                     {}, ["samples"])
        signal = complex16(raw)
        first, last = c["start_sample"], c["start_sample"] + c["cp"] + c["useful"]
        sent, rest = signal[first:last], np.concatenate([signal[:first], signal[last:]])
        root = zadoff_chu.frequency_domain(c["u"], 0)[0]
        expected = c["samples"] * np.conj(root) / abs(root)
        rms = np.sqrt(np.mean(np.abs(expected) ** 2))
        gain = np.sqrt(np.mean(np.abs(sent) ** 2)) / rms
        difference = float(np.abs(sent / gain - expected).max() / rms)
        largest = max(largest, difference)
        if difference < PRACH_TOLERANCE and not rest.any():
            equal += 1
        else:
            print(f"  {name}: difference {difference:.4f}, gain {gain:.3f}, rest empty: "
                  f"{not rest.any()}")
    return Outcome(len(cases), equal, {}, largest)


COMPARISONS = {
    "pucch_format_0": compare_pucch(0),
    "pucch_format_1": compare_pucch(1),
    "pucch_format_2": compare_pucch(2, format_2_limits),
    "pucch_format_2_coding": compare_format_2_coding,
    "pusch": compare_pusch(lambda: (stored("pusch.vec"), {})),
    "pusch_uci": compare_pusch(lambda: (stored("pusch_uci.vec"), {})),
    "uci_mapping": compare_pusch(mapping_signals),
    "prach": compare_prach,
}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--oai", type=pathlib.Path, help="directory of the simulators")
    parser.add_argument("--record", action="store_true", help="write oai_evidence.json")
    parser.add_argument("names", nargs="*", metavar="comparison", help="only these: "
                        + ", ".join(COMPARISONS))
    arguments = parser.parse_args()
    if set(arguments.names) - set(COMPARISONS) or (arguments.record and arguments.names):
        parser.error("unknown comparison, or an incomplete run to record")
    directory = arguments.oai
    if directory is None and os.environ.get("GSTACK_PEERS_DIR"):
        directory = pathlib.Path(os.environ["GSTACK_PEERS_DIR"], "oai")
    if directory is not None and not directory.is_dir():
        print(f"FAILED: no simulators in {directory}")
        return 1
    if directory is None or not shutil.which("gdb"):
        print("SKIPPED: neither --oai DIR nor GSTACK_PEERS_DIR, or no gdb, nothing compared")
        return SKIPPED
    directory = directory.resolve()

    results, failed = {}, []
    for name in arguments.names or COMPARISONS:
        outcome = COMPARISONS[name](directory)
        results[name] = {"vectors": outcome.compared, "equal": outcome.equal,
                         "not_compared": outcome.skipped}
        print(f"{name}: {outcome.equal} of {outcome.compared} equal, largest difference "
              f"{outcome.largest:.1e}, not compared: {outcome.skipped or 'nothing'}", flush=True)
        if outcome.equal != outcome.compared or not outcome.compared:
            failed.append(name)
    commit = (directory / ".stamp").read_text(encoding="utf-8").split()[0]
    if arguments.record and not failed:
        EVIDENCE.write_text(json.dumps({"source": URL, "commit": commit, "comparisons": results},
                                       indent=2) + "\n", encoding="utf-8")
    recorded = json.loads(EVIDENCE.read_text(encoding="utf-8"))
    changed = [name for name, result in results.items()
               if recorded["comparisons"].get(name) != result]
    for name in failed:
        print(f"FAILED: {name} differs from the model")
    for name in changed:
        print(f"FAILED: {name} differs from {EVIDENCE.name}")
    if recorded["commit"] != commit:
        print(f"FAILED: {EVIDENCE.name} is about commit {recorded['commit']}, not {commit}")
    return 1 if failed or changed or recorded["commit"] != commit else 0


if __name__ == "__main__":
    sys.exit(main())
