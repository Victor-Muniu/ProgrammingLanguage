# Kodi — a compiled language for Kenyan payroll tax

**Kodi** (Swahili for *tax*) is a small, statically typed programming language
with a real compiler, `kodic`, written in C11. Its flagship program,
[`examples/kenya_paye.kodi`](examples/kenya_paye.kodi), computes every
statutory payroll deduction under current Kenyan law (PAYE, NSSF, SHIF,
Affordable Housing Levy and the reliefs and allowable deductions).

```
source.kodi ─lex─▶ tokens ─parse─▶ AST ─sema─▶ typed AST ─codegen─▶ C11 ─cc─▶ native executable
```

## Quick start

```sh
make                      # builds build/kodic (the compiler)
make paye                 # compiles examples/kenya_paye.kodi, showing every phase
./build/kenya_paye                    # sample company payroll + register
./build/kenya_paye 150000             # payslip for a KES 150,000 gross salary
./build/kenya_paye 150000 10000 25000 6000 5000
#                  gross  pension mortgage-interest insurance-premium medical-fund
make test                 # full test suite
```

`make paye` shows the compiler working:

```
[kodic] read      examples/kenya_paye.kodi (10752 bytes)  (0.07 ms)
[kodic] lex       1961 tokens  (0.15 ms)
[kodic] parse     32 top-level declarations  (0.06 ms)
[kodic] sema      3 structs, 16 constants, 13 functions type-checked  (0.10 ms)
[kodic] codegen   26767 bytes of C  (0.14 ms)
[kodic] cc        cc -std=c11 -O2 -w -o build/kenya_paye /tmp/kodi-5Rql5B.c -lm -> build/kenya_paye
```

Each phase can also be inspected on its own:

| command | shows |
|---|---|
| `kodic --tokens file.kodi` | the token stream with line:column positions |
| `kodic --ast file.kodi` | the type-annotated syntax tree (after constant folding) |
| `kodic --emit-c file.kodi` | the generated C translation unit |
| `kodic --check file.kodi` | diagnostics only |
| `kodic --run file.kodi -- args` | compile and execute |
| `kodic -v file.kodi -o out` | every phase with timings and the exact `cc` command |
| `kodic --keep-c ...` | keep the intermediate `.c` file next to the binary |

CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) builds the compiler with
GCC and Clang, runs the test suite, compiles and runs the payroll, writes the
payroll to the job summary, and uploads `kodic`, the PAYE binary and its
generated C as build artifacts.

## Sample output

```
================================================
  PAYSLIP - Wanjiru Mwangi
  KRA PIN: A034567890D
------------------------------------------------
  Gross pay                           100,000.00
------------------------------------------------
  Statutory deductions
    NSSF Tier I                           540.00
    NSSF Tier II                        5,460.00
    SHIF (2.75%)                        2,750.00
    Housing Levy (1.5%)                 1,500.00
------------------------------------------------
  PAYE computation
    Allowable pension (incl. NSSF)      6,000.00
    Taxable pay                        89,750.00
    Tax on taxable pay                 21,708.35
    Less personal relief                2,400.00
    PAYE                               19,308.35
------------------------------------------------
  Total deductions                     29,558.35
  NET PAY                              70,441.65
```

## Kenyan tax rules implemented

All parameters are named constants at the top of `kenya_paye.kodi`, so a new
Finance Act is a one-line change.

| item | rule (monthly) |
|---|---|
| PAYE bands | 10% to 24,000 · 25% to 32,333 · 30% to 500,000 · 32.5% to 800,000 · 35% above (Finance Act 2023) |
| Personal relief | KES 2,400, non-refundable |
| Insurance relief | 15% of life/education/health premiums, max KES 5,000 |
| NSSF | 6% employee + 6% employer; Tier I to LEL KES 9,000, Tier II to UEL KES 108,000 (NSSF Act 2013, year-4 rates from Feb 2026; max KES 6,480) |
| SHIF | 2.75% of gross, minimum KES 300 — deductible before PAYE |
| Affordable Housing Levy | 1.5% employee + 1.5% employer — deductible before PAYE |
| Pension deduction | NSSF + registered pension, capped at KES 30,000 |
| Mortgage interest | capped at KES 30,000 |
| Post-retirement medical fund | capped at KES 15,000 |

The deductibility of SHIF and the Housing Levy, and the raised caps, follow the
Tax Laws (Amendment) Act 2024, in force since 27 December 2024.

These figures reflect the law as I understood it at the time of writing. Check
current rates with KRA, NSSF and SHA before relying on the output for real
payroll.

**Verification:** `tests/reference_paye.py` implements the same rules
independently, using exact `Decimal` arithmetic. The test suite runs the
compiled Kodi program on thousands of random salaries plus every band
boundary, and requires agreement **to the cent**.

## The language

```kodi
const RATES: [num] = [0.10, 0.25, 0.30];      // constants (any type, initialised before main)

struct Employee { name: str, gross: num }     // value-type records

fn net(e: Employee) -> num {                  // typed functions
    let tax = e.gross * RATES[0];             // `let` = immutable, `var` = mutable
    return e.gross - tax;
}

fn main() {
    var staff: [Employee] = [];               // arrays are growable references
    push(staff, Employee { name: "Achieng", gross: 50_000 });
    for i in 0..len(staff) {                  // half-open integer ranges
        let e = staff[i];
        if e.gross > 24_000 and e.name != "" {
            print(e.name, ": KES ", money(net(e)));
        } elif e.gross == 0 {
            print("unpaid");
        } else {
            print("below threshold");
        }
    }
}
```

* **Types:** `int` (64-bit, overflow-checked), `num` (IEEE double), `bool`, `str`,
  arrays `[T]`, and `struct`s. `int` widens implicitly to `num`; never the reverse
  (`to_int` truncates explicitly).
* **Statements:** `let`, `var`, `=`, `+= -= *= /=`, `if / elif / else`, `while`,
  `for i in a..b`, `break`, `continue`, `return`. `main` may return `int` as the exit status.
* **Operators:** `+ - * / %`, comparisons, `and or not`, string `+` and comparison.
  Integer `/` truncates; mixed arithmetic is `num`.
* **Builtins:** `print write str money fmt lpad rpad min max abs floor ceil round pow sqrt
  to_int to_num len push arg_count arg_num arg_str assert exit`.
  `round(x, 2)` and `money(x)` use decimal-correct half-up rounding, so `1.005 → 1.01`.
* **Runtime safety:** array bounds, integer overflow and division by zero are checked,
  and errors report the Kodi source line (exit status 70).

### Compile-time checks

The compiler reports every error it finds in one run, with a source excerpt:

```
payroll.kodi:4:11: error: operator '+' cannot be applied to 'int' and 'bool'
     4 |   print(x + true);
       |           ^
```

It checks:

* type mismatches and wrong argument counts
* undeclared names
* assignment to `let` bindings or constants
* missing returns on some paths
* `break` outside a loop
* infinitely sized (self-containing) structs
* constants used before initialisation

It also warns about variables that are never read, functions that are never
called, and unreachable code.

## Compiler architecture

| file | role |
|---|---|
| `src/lexer.c` | hand-written scanner: nested block comments, `1_000_000` digit separators, escapes |
| `src/parser.c` | recursive descent + precedence climbing; panic-mode recovery (one typo → one error); Rust-style struct-literal disambiguation in `if`/`while` headers |
| `src/sema.c` | multi-pass checker (structs → signatures → constants → bodies), bidirectional type inference for `[]` and literal widening, constant folding with overflow detection, all-paths-return analysis, mutability rules |
| `src/codegen.c` | emits C11: monomorphised array types with bounds-checked accessors, structs in topological order, unique C names so Kodi shadowing is preserved, RHS-first evaluation for writes through arrays |
| `runtime/kodi_rt.h` | runtime embedded into `kodic` at build time by `tools/embed.c`, so the compiler is a single binary |
| `src/main.c` | driver; invokes the C compiler with `posix_spawn` (no shell), `KODI_CC` selects it |

The generated C compiles cleanly under `-Wall -Wextra -Werror`; the test suite
enforces this for every test program. The compiler's own sources build
warning-free under `-Wall -Wextra -Wpedantic -Wshadow`, and the test suite also
passes under AddressSanitizer and UBSan.

## Tests

```
make test
```

* `tests/run/` — programs whose output must match `*.expected`. This includes
  checks that runtime errors (out-of-bounds index, integer overflow) are caught.
* `tests/errors/` — programs that must fail to compile with a specific message.
* the differential PAYE test against the Decimal reference implementation
  (`PAYE_CASES=5000 make test` for more salaries).
