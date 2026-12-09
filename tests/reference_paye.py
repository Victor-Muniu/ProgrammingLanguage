#!/usr/bin/env python3
"""Independent reference implementation of the Kenyan PAYE rules, written with
exact Decimal arithmetic. The test suite compiles examples/kenya_paye.kodi and
checks that, for thousands of random salaries, it agrees with this model to
the cent (differential testing)."""
import random
import subprocess
import sys
from decimal import ROUND_HALF_UP, Decimal as D

BANDS = [(D(24_000), D("0.10")), (D(32_333), D("0.25")), (D(500_000), D("0.30")), (D(800_000), D("0.325"))]
TOP_RATE = D("0.35")
PERSONAL_RELIEF = D(2_400)
NSSF_RATE, NSSF_LEL, NSSF_UEL = D("0.06"), D(9_000), D(108_000)
SHIF_RATE, SHIF_MIN = D("0.0275"), D(300)
AHL_RATE = D("0.015")


def r2(x):
    return x.quantize(D("0.01"), rounding=ROUND_HALF_UP)


def paye(gross, pension=D(0), mortgage=D(0), premium=D(0), prmf=D(0)):
    nssf = r2(NSSF_RATE * min(gross, NSSF_LEL)) + r2(NSSF_RATE * max(D(0), min(gross, NSSF_UEL) - NSSF_LEL))
    shif = r2(max(gross * SHIF_RATE, SHIF_MIN))
    ahl = r2(gross * AHL_RATE)
    taxable = max(D(0), gross - min(nssf + pension, D(30_000)) - shif - ahl - min(mortgage, D(30_000)) - min(prmf, D(15_000)))
    tax, lower = D(0), D(0)
    for upper, rate in BANDS:
        if taxable <= lower:
            break
        tax += (min(taxable, upper) - lower) * rate
        lower = upper
    else:
        if taxable > lower:
            tax += (taxable - lower) * TOP_RATE
    tax = r2(tax)
    relief = min(PERSONAL_RELIEF, tax)
    ins = r2(min(premium * D("0.15"), D(5_000)))
    p = max(D(0), tax - relief - ins)
    net = gross - nssf - shif - ahl - p - pension - prmf
    return [r2(v) for v in (gross, nssf, shif, ahl, taxable, p, net)]


def main():
    exe = sys.argv[1]
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
    rng = random.Random(254)  # Kenya's calling code; deterministic
    cases = [D(x) for x in (0, 1, 100, 8_999, 9_000, 9_001, 10_909, 24_000, 32_333, 50_000, 107_999,
                            108_000, 108_001, 500_000, 800_000, 800_001, 5_000_000)]
    cases += [r2(D(rng.uniform(0, 2_000_000))) for _ in range(n)]
    failures = 0
    for i, gross in enumerate(cases):
        extra = [D(0)] * 4
        if i % 3 == 0:
            extra = [r2(D(rng.uniform(0, 50_000))) for _ in range(4)]
        args = [exe, "--raw", str(gross)] + [str(x) for x in extra]
        got = subprocess.run(args, capture_output=True, text=True, check=True).stdout.split()
        want = [f"{v:.2f}" for v in paye(gross, *extra)]
        if got != want:
            failures += 1
            if failures <= 10:
                print(f"MISMATCH gross={gross} extra={extra}\n  kodi: {got}\n  ref:  {want}")
    print(f"differential PAYE test: {len(cases) - failures}/{len(cases)} salaries agree to the cent")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
