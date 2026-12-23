"""Decibel conversions in decimal arithmetic: libm's pow and log10 may differ in the last bit."""

import decimal

_CONTEXT = decimal.Context(prec=40)


def _exact(value):
    return value if isinstance(value, decimal.Decimal) else decimal.Decimal(repr(value))


def power_ratio(db):
    """10^(db/10) as a Decimal."""
    return _CONTEXT.power(10, _CONTEXT.divide(_exact(db), 10))


def amplitude(db):
    """10^(db/20) as a float."""
    return float(_CONTEXT.power(10, _CONTEXT.divide(_exact(db), 20)))


def from_power_ratio(ratio):
    """10*log10(ratio) as a float."""
    return float(_CONTEXT.multiply(10, _CONTEXT.log10(_exact(ratio))))

