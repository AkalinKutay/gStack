"""Synchronization signals, TS 38.211 V17.11.0 clauses 7.4.2.2.1 and 7.4.2.3.1."""

import numpy as np

LENGTH = 127


def _m_sequence(tap, initial):
    """x(i+7) = x(i+tap) + x(i) mod 2; initial lists x(6) .. x(0) as printed."""
    x = list(reversed(initial))
    for i in range(LENGTH - 7):
        x.append((x[i + tap] + x[i]) % 2)
    return x


PSS_X = _m_sequence(4, [1, 1, 1, 0, 1, 1, 0])
SSS_X0 = _m_sequence(4, [0, 0, 0, 0, 0, 0, 1])
SSS_X1 = _m_sequence(1, [0, 0, 0, 0, 0, 0, 1])


def pss(n_id_2):
    return np.array([1 - 2 * PSS_X[(n + 43 * n_id_2) % LENGTH] for n in range(LENGTH)],
                    dtype=np.int8)


def sss(n_id_1, n_id_2):
    m0 = 15 * (n_id_1 // 112) + 5 * n_id_2
    m1 = n_id_1 % 112
    return np.array([(1 - 2 * SSS_X0[(n + m0) % LENGTH]) * (1 - 2 * SSS_X1[(n + m1) % LENGTH])
                     for n in range(LENGTH)], dtype=np.int8)
