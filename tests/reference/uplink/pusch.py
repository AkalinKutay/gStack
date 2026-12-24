"""PUSCH transmitter of the UE: CP-OFDM, one layer, one antenna port, one slot, with UL-SCH.

TS 38.212 V17.13.0 clause 6.2, TS 38.211 V17.11.0 clauses 6.3.1 and 6.4.1.1. The PUSCH data has unit
average power per resource element (beta_PUSCH = 1).

Not modelled: PUSCH without UL-SCH (UCI only). The UE sends it for a CSI request with UL-SCH
indicator 0; the gNB configures only periodic CSI on the PUCCH and never sends such a request.
"""

import collections
import dataclasses
from fractions import Fraction

import numpy as np

from coding import crc, segmentation, shared_channel
from ofdm import modulation
from uplink import dmrs, scrambling, uci_coding, uci_multiplexing

SYMBOLS_PER_SLOT = 14


@dataclasses.dataclass(frozen=True)
class Grant:
    """Everything that is not payload. Resource blocks in `prb` count from the start of the BWP,
    bwp_start and carrier_start are common resource block numbers."""
    slot: int
    rnti: int
    data_scrambling_id: int
    dmrs_scrambling_id: int
    prb: tuple                      # one tuple of resource blocks per hop, ascending
    qm: int
    rate: Fraction
    rv: int = 0
    tbs_lbrm: int = None            # None: I_LBRM = 0
    carrier_prb: int = 51
    carrier_start: int = 0
    bwp_start: int = 0
    mapping_type: str = "A"
    start_symbol: int = 0
    symbols: int = 14
    additional_position: int = 1    # dmrs-AdditionalPosition: pos0 .. pos3
    type_a_position: int = 2
    dmrs_port: int = 0
    n_scid: int = 0
    cdm_groups_without_data: int = 2
    offsets: uci_multiplexing.Offsets = uci_multiplexing.Offsets(0, 0, 0, 3)

    @property
    def hopping(self):
        return len(self.prb) == 2


Allocation = collections.namedtuple("Allocation", "hops dmrs ul_sch uci")
# dmrs_mask: bit l set for DM-RS in slot symbol l; coded: streams by owner before multiplexing;
# owners, owners_rate_matched: resource grids of uci_multiplexing owners after and before step 5 of
# TS 38.212 clause 6.2.7.
Transmission = collections.namedtuple(
    "Transmission",
    "grid owners owners_rate_matched plan counts placement coded g scrambled symbols dmrs_mask")


def allocation(grant):
    """Resource elements of the PUSCH; symbols and subcarriers count from its start."""
    hops = dmrs.hop_lengths(grant.symbols, grant.hopping)
    positions = [l - grant.start_symbol for hop in dmrs.positions(
        grant.mapping_type, grant.start_symbol, grant.symbols, grant.additional_position,
        grant.type_a_position, grant.hopping) for l in hop]
    blocks = len(grant.prb[0])
    beside = dmrs.data_subcarriers(grant.cdm_groups_without_data)
    ul_sch = [[12 * n + k for n in range(blocks) for k in (beside if l in positions else range(12))]
              for l in range(grant.symbols)]
    uci = [[] if l in positions else ul_sch[l] for l in range(grant.symbols)]
    return Allocation(hops, positions, ul_sch, uci)


def transmit(grant, tb, harq_ack=(), csi1=(), csi2=()):
    where = allocation(grant)
    sizes = (len(harq_ack), len(csi1), len(csi2))
    size = len(tb) + crc.length(segmentation.transport_block_crc(len(tb)))
    plan = segmentation.plan(size, segmentation.base_graph(len(tb), grant.rate))

    counts = uci_multiplexing.coded_symbols(sizes, grant.offsets, [len(e) for e in where.uci],
                                            where.dmrs, plan.blocks * plan.k)
    placement = uci_multiplexing.multiplex(where.ul_sch, where.uci, where.dmrs, where.hops,
                                           sizes[0], counts)
    coded = {uci_multiplexing.UL_SCH: shared_channel.encode(
        tb, grant.rate, grant.qm, 1, placement.ul_sch * grant.qm, [grant.rv],
        grant.tbs_lbrm)[3][grant.rv]}
    for owner, bits, count in ((uci_multiplexing.HARQ_ACK, harq_ack, counts.ack),
                               (uci_multiplexing.CSI_PART1, csi1, counts.csi1),
                               (uci_multiplexing.CSI_PART2, csi2, counts.csi2)):
        if count:
            coded[owner] = uci_coding.encode(bits, count * grant.qm, grant.qm)

    g = uci_multiplexing.sequence(where.ul_sch, placement, coded, grant.qm)
    scrambled = scrambling.scramble(g, grant.rnti, grant.data_scrambling_id)
    symbols = modulation.modulate(scrambled, grant.qm)
    grids = map_to_grid(grant, where, placement, symbols)
    mask = sum(1 << (grant.start_symbol + l) for l in where.dmrs)
    return Transmission(*grids, plan, counts, placement, coded, g, scrambled, symbols, mask)


def map_to_grid(grant, where, placement, symbols):
    """Clauses 6.3.1.6, 6.3.1.7 and 6.4.1.1.3 of TS 38.211."""
    grid = np.zeros((SYMBOLS_PER_SLOT, 12 * grant.carrier_prb), dtype=np.complex128)
    owners, rate_matched = (np.zeros(grid.shape, dtype=np.uint8) for _ in range(2))
    amplitude = dmrs.amplitude(grant.cdm_groups_without_data)
    source = iter(symbols)
    for l in range(grant.symbols):
        slot_symbol = grant.start_symbol + l
        blocks = [grant.bwp_start + n for n in grant.prb[int(l >= where.hops[0])]]
        for k in where.ul_sch[l]:
            column = dmrs.carrier_index(blocks[k // 12], grant.carrier_start) + k % 12
            grid[slot_symbol, column] = next(source)
            owners[slot_symbol, column] = placement.final[l, k]
            rate_matched[slot_symbol, column] = placement.rate_matched[l, k]
        if l in where.dmrs:
            for crb in blocks:
                values = dmrs.resource_block(grant.slot, slot_symbol, crb, grant.dmrs_port,
                                             grant.dmrs_scrambling_id, grant.n_scid)
                for k, value in values.items():
                    column = dmrs.carrier_index(crb, grant.carrier_start) + k
                    if grid[slot_symbol, column] != 0:
                        raise ValueError("DM-RS port of a CDM group that carries data")
                    grid[slot_symbol, column] = amplitude * value
                    owners[slot_symbol, column] = uci_multiplexing.DMRS
                    rate_matched[slot_symbol, column] = uci_multiplexing.DMRS
    if next(source, None) is not None:
        raise ValueError("modulation symbols left over")
    return grid, owners, rate_matched
