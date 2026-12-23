"""UL-SCH and DL-SCH coding from the transport block to g_0 .. g_(G-1).

TS 38.212 V17.13.0 clauses 6.2.1-6.2.6 and 7.2.1-7.2.6.
"""

import numpy as np

from coding import crc, ldpc, ldpc_rate_match, segmentation


def encode(tb, rate, qm, layers, g, redundancy_versions, tbs_lbrm=None):
    """(plan, N_cb, E_r, {rv: g bits}). tbs_lbrm is None for I_LBRM = 0."""
    b = crc.attach(tb, segmentation.transport_block_crc(len(tb)))
    plan, blocks = segmentation.segment(b, segmentation.base_graph(len(tb), rate))
    coded = [ldpc.encode(plan.base_graph, plan.z, block) for block in blocks]
    n_cb = ldpc_rate_match.circular_buffer_size(len(coded[0][0]), tbs_lbrm, plan.blocks)
    lengths = ldpc_rate_match.output_lengths(g, layers, qm, plan.blocks)
    output = {
        rv: np.concatenate([
            ldpc_rate_match.rate_match(d, null, plan.base_graph, plan.z, n_cb, rv, e, qm)[0]
            for (d, null), e in zip(coded, lengths)])
        for rv in redundancy_versions}
    return plan, n_cb, lengths, output
