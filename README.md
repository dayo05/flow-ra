# 검토용 비교 도구

`compile.py`는 같은 C 소스에서 **Greedy**와 **Flow** 두 실행 파일(또는 목적 파일)을
만들고, 호스트에서 바로 실행해 커널별 시간과 기하평균 변화율을 출력합니다.
`uno` 대상만 같은 IR에서 LLVM 기본 **PBQP** 객체를 하나 더 만들어 세 할당기를
같은 보드에서 비교합니다. 다른 대상은 PBQP를 만들지 않고 Greedy를 기준으로 둡니다.
코드 생성은 모두 LLVM(`clang`, `llc`)이 하고, 이 저장소의 Python은 빌드 순서와
결과 집계만 담당합니다.

보고서 본문: `1차-최종보고서.pdf`

## 준비

- LLVM 24.0.0git SDK (`clang`, `llc`) — 보고서 §10의 커밋 `63b30c97f608`
- Python 3.10 이상
- Flow 플러그인 트리: 동봉한 `flow-direct/` (압축 없이 그대로 들어 있음)

```sh
export LLVM_PREFIX=/path/to/llvm-nightly-sdk
```

## 실행

```sh
# macOS (Apple Silicon)
python3 compile.py apple-m1 kernels/kernels.c --flow-root flow-direct

# Windows (amd64). LLVM_PREFIX를 먼저 설정합니다.
compile.bat amd64 kernels\kernels.c --flow-root flow-direct
```

출력 예:

```
built build/kernels-greedy.o
built build/kernels-flow.o
built build/kernels-greedy
built build/kernels-flow
  matmul   greedy    2271.00 us   flow    2031.00 us    -10.57%
  wht      greedy    2997.00 us   flow    2636.00 us    -12.05%
  branch   greedy   30593.00 us   flow   30716.00 us     +0.40%
  fir      greedy   15767.00 us   flow   15754.00 us     -0.08%

apple-m1: geometric mean vs Greedy -5.75% over 4 kernels
```

- 두 바이너리(uno는 세 바이너리)의 **checksum이 다르면 즉시 중단**합니다. 잘못
  컴파일된 코드를 빠르다고 기록하지 않기 위해서입니다.
- 각 커널은 `--repeats`회 반복하고 중앙값을 씁니다(기본 5회).
- 반복 횟수는 `--iterations`로 바꿉니다(기본 200000).

## 커널

| 이름 | 성격 | 압력 지점 |
| --- | --- | --- |
| `matmul` | 4×4 정수 행렬 곱 | 16개 동시 생존 값 |
| `wht` | 32점 Walsh–Hadamard | 32개 동시 생존 값 |
| `branch` | 데이터 의존 분기 누적 | 제어 흐름 의존 배정 |
| `fir` | 16탭 고정소수점 FIR | 16개 동시 입력, 스필 압력 |

`kernels/kernels.c`는 `<stdint.h>`만 쓰므로 호스트와 베어메탈에서 같은 소스가
컴파일됩니다.

## 타깃별 실행

| 타깃 | 명령 | 실행 방법 |
| --- | --- | --- |
| `apple-m1` | `python3 compile.py apple-m1 ...` | 자동 링크·실행 |
| `amd64` | `compile.bat amd64 ...` | Windows에서 자동 링크·실행 |
| `cortex-m33` | `python3 compile.py cortex-m33 ... --device` | OpenOCD(STM32H533, ST-LINK)로 플래시 후 시리얼에서 `RESULT` 수집 |
| `esp32c6` | `python3 compile.py esp32c6 ... --device` | OpenOCD로 플래시 후 시리얼에서 `RESULT` 수집 |
| `uno` | `python3 compile.py uno ... --device --port <포트>` | `avrdude`로 플래시 후 UART에서 `RESULT` 수집 |

호스트와 타깃이 다르면 `compile.py`는 목적 파일만 만들고 `--device` 실행 방법을
안내합니다. 보드 실측에는 해당 보드와 디버거가 연결되어 있어야 합니다.

## 랜덤 2,000개 코퍼스

`generator/`에 보고서 5절 랜덤 행과 §10 재현 절차가 쓰는 코퍼스의 구성과 생성기가
있습니다. 동결 코퍼스는 `flow-direct/verification/amd64-cases.json.gz`에 소스와
기대 객체 해시가 함께 들어 있어 그대로 재검증할 수 있고, 같은 설계로 새 코퍼스를
뽑으려면 다음을 실행합니다.

```sh
python3 generator/gen_amd64_corpus.py --out corpus.json.gz
python3 generator/check_corpus.py flow-direct/verification/amd64-cases.json.gz
python3 generator/exercise_corpus.py --llvm $LLVM_PREFIX --flow-root flow-direct --limit 200
```

`exercise_corpus.py`는 생성 코퍼스 일부를 Greedy와 Flow로 각각 컴파일해 객체가
실제로 달라지는지(압력이 걸리는지) 확인합니다. 동봉한 `generator/exercise-200.json`이
앞 200개 함수의 실행 결과이고, 175개는 두 객체가 같고 25개(전부 holdout)는
달랐습니다. 보드 실행에 쓴 2,000개 코퍼스도 `generator/board-corpus/`에 그대로
넣었습니다(`cases.c.gz`, `design.json`, `support.c`).

자세한 내용은 `generator/README.md`를 보십시오.

### STM32H533 (Cortex-M33, OpenOCD + ST-LINK)

```sh
python3 compile.py cortex-m33 kernels/kernels.c --flow-root flow-direct \
  --device --openocd-board st_nucleo_h5 --json build/h533.json
```

OpenOCD가 ST-LINK로 이미지를 올리고 UART에서 `RESULT` 줄을 읽습니다. 다른
보드는 `--openocd-board`에 해당 보드 설정을 넘깁니다. 디버거가 ST-LINK가
아니면 OpenOCD 보드 설정과 `--toolchain`의 `arm-none-eabi-gcc` 경로를 맞춥니다.

### ESP32-C6 (OpenOCD)

```sh
python3 compile.py esp32c6 kernels/kernels.c --flow-root flow-direct \
  --device --openocd-board esp32c6-builtin --json build/c6.json
```

시리얼에서 `RESULT <커널> <ns> <반복> <checksum>` 줄을 읽어 두 이미지를 비교합니다.

### Uno (AVR)

Uno는 Greedy, PBQP, Flow 세 객체를 만들고, `--device`를 주면 같은 보드에서
세 이미지를 차례로 플래시해 커널별 사이클과 checksum을 비교합니다.

```sh
export PATH=/path/to/avr-binutils/bin:$PATH      # avr-ld
python3 compile.py uno kernels/kernels.c --flow-root flow-direct \
  --device --port /dev/cu.usbmodem21101 --repeats 3
```

Flow 빌드는 AVR 객체를 링크할 때 `ld.lld`가 필요합니다. `PATH`에 없으면
`FLOW_AVR_LD_LLD`로 경로를 지정합니다. PBQP는 `llc -regalloc=pbqp`로 같은
IR에서 만들어지므로 추가 도구가 필요하지 않습니다.

## 컴파일 시간과 정적 비용 (Apple arm64)

Apple arm64의 후보 선택은 예전에 후보마다 `llc`를 다시 실행하고 `llvm-objdump`와
`llvm-mca`를 별도 프로세스로 띄워 비용을 쟀습니다. 지금은 `flow-direct/native/tools/StaticCost.cpp`가
목적 파일을 프로세스 안에서 읽어 AArch64 디코더로 명령을 풀고, 같은 프로세스의
스케줄링 모델로 처리량·지연·uop을 계산합니다. 후보 비교 35회의 외부 프로세스는
35회에서 0회가 됐고, 함수 하나를 재는 데 약 25 ms가 걸립니다. 후보 탐색도 28개에서
20개로 줄였는데, 뺀 후보는 기존 선택 규칙에서 한 번도 이기지 못한 중복 순서입니다.

전체 C→목적 파일 벽시계 시간(Apple M1 Pro, 8쌍 중앙값)은 Apple arm64가
**0.23→6.97초에서 0.20→2.48초**(+2,911%→+1,150%)가 됐습니다. 같은 조건에서
AMD64는 +53.4%, Cortex-M33은 +53.0%, ESP32-C6은 +53.0%, Uno는 +1,384%입니다.
남은 차이는 후보 수와 Thumb·AVR 정책 탐색에서 옵니다.

`seven.c` 커널 묶음의 정적 지표는 `llvm-mca` 총 사이클 701→693이고, 기계어는
1,189→1,272명령, 5,264→5,592바이트로 늘었습니다. 이 경로로 다시 잰 공개 프로그램
21개의 변화율은 Apple arm64에서 −0.42%(11개 개선, 10개 증가)이고, 가장 큰 증가는
PicoJPEG +4.25%입니다.

## Cortex-M33의 좁은 레지스터 tier

Thumb-2는 모든 피연산자가 `r0`–`r7`일 때만 16비트 형식으로 줄어듭니다. `GapFlow.h`의
`solveTieredGaps`는 같은 flow를 두 번 풉니다. 첫 번째는 16비트 형식에 쓸 수 있는
값만 `r0`–`r7` 용량으로 유지 여부를 정하고, 두 번째는 그 결정을 점유로 넣은 채
나머지 값을 전체 레지스터로 풉니다. 그 결과는 `selectOrSplit`에서 `r0`–`r7`
우선순위로 선형 실현됩니다. 플래그는 `-flow-ra-tiered-flow`이고 기본값은 꺼짐입니다.

H533 공개 21개와 holdout 1개, `seven.c` 고정 해시를 tier를 켠 상태로 다시 만들었을 때 이미지가
바뀌지 않았습니다. 즉 이 코퍼스에서는 같은 배정을 더 단순한 경로로 재구성한
것이며, 새 입력에서의 이득은 별도 측정이 필요합니다.

## 보드별 공개 벤치마크

같은 공개 프로그램 집합과 H533 holdout 1개를 실물 보드와 호스트에서 다시 측정했습니다. 변화율은 기본 Greedy
대비 geometric mean이며 음수가 개선입니다.

| 타깃 | 프로그램 | 결과 | 개선/동률/증가 |
| --- | --- | --- | --- |
| STM32H533 | 공개 21 | −2.69% | 19 / 2 / 0 |
| STM32H533 | holdout 1 | −1.04% | 1 / 0 / 0 |
| ESP32-C6 | 공개 21 | −1.82% | 18 / 3 / 0 |
| Apple arm64 | 공개 21 | −0.42% | 11 / 0 / 10 |

## 파일

- `compile.py` — 빌드·링크·벤치마크 진입점
- `compile.bat` — Windows 진입점
- `kernels/kernels.c` — 벤치마크 커널 4개(uno는 Greedy·PBQP·Flow 3종)
- `harness/host_main.c` — 호스트 실행·타이밍 harness
- `flow-direct/` — Flow 플러그인 동결판(보고서 §10 재현 절차와 동일)
- `1차-최종보고서.pdf` — 1차 보고서

빌드 산출물은 `build/<target>/`에 타깃별로 따로 저장됩니다.

## 주의

- 이 도구는 **비교용 프로토타입**입니다. Flow 빌드는 보고서 §9에 적은 대로
  직렬 후보 탐색을 하므로 Greedy보다 컴파일이 느립니다. 실행 시간 비교는
  목적 파일이 만들어진 뒤의 이야기입니다.
- 측정값은 기기·부하에 따라 달라집니다. 보고서의 수치는 각 절에 적은 조건에서
  측정한 값이며, 이 도구의 출력과 절대값이 같다고 주장하지 않습니다.
