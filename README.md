# flow-ra

LLVM 24.0.0git(커밋 `63b30c97f608`)용 레지스터 할당기 실험 코드입니다. 같은 소스에서
LLVM 기본 Greedy와 이 할당기(Flow)를 각각 빌드해 실행 시간과 코드 크기를 비교합니다.

## 접근

1단계는 함수를 프레임 단위 그래프로 접고, minimum-cost flow로 어떤 값을 레지스터에
유지할지, 어떤 값의 live range를 나눌지 정합니다. 2단계는 그 계획을 실제 물리
레지스터, 호출 규약, 인코딩 제약에 맞춰 배정합니다. LLVM이 target 제약, live range,
spill 삽입, 최종 rewriting을 담당하고, 이 코드는 계획과 배정 결정만 냅니다.

비용 항(저장·reload, 인코딩, 루프 residency, copy 등)이 명시되어 있어 결정을 추적할 수
있고, 가중치를 바꾸면 다른 절충점을 고를 수 있습니다. 목표는 고정된 비용으로
Greedy를 앞서는 것이 아니라, 비용을 조정할 수 있는 구조로 같은 성능에 도달하는
것입니다.

## 측정 결과

같은 LLVM 커밋의 기본 Greedy와 `-O3`로 비교했습니다.

- 보드 3종(Uno R3, STM32H533 Cortex-M33, ESP32-C6) 커널 7개 모두 동률이거나 사이클 감소.
  Uno 행렬 곱 8,208 → 6,932사이클(−15.55%), ESP32-C6 32점 Walsh–Hadamard
  396.78 → 331.91사이클(−16.35%), Uno 7커널 geometric mean −7.56%.
- 공개 프로그램 21개 CPU 시간: AMD64 −3.56%, Apple arm64 −0.04% (geometric mean).
- 랜덤 함수 2,000개: AMD64 −2.44%, ARM64 +0.22%.
- Uno에서 LLVM 기본 PBQP 대비 사이클 −43.3%.

컴파일 시간은 Greedy보다 깁니다(AMD64 +54.5%, Cortex-M33 +55.4%, ESP32-C6 +58.1%,
Apple arm64 +2,911%, Uno +1,255%). 현재 드라이버가 `llc`와 `llvm-mca`를 여러 번
호출하는 직렬 구조이기 때문이며, 알고리즘 자체의 비용이 아닙니다.

## 구성

| 경로 | 내용 |
| --- | --- |
| `flow-direct/native/` | 할당기 소스. `FlowRA.cpp`와 target별 비용 헤더, `avr/` |
| `flow-direct/driver` | LLVM SDK 탐색, 플러그인 캐시 빌드, 컴파일 옵션 결정 |
| `flow-direct/compile.sh` | C 파일을 목적 파일로 컴파일하는 진입점 |
| `flow-direct/verify.py` | 고정 객체 해시 대조 |
| `compile.py`, `compile.bat` | Greedy/Flow 두 바이너리를 만들어 바로 벤치마크 |
| `harness/` | 호스트·베어메탈 실행 harness |
| `kernels/kernels.c` | 벤치마크 커널 4개 |
| `generator/` | 랜덤 함수 코퍼스 생성기와 보드 코퍼스 |

## 준비

- LLVM 24.0.0git SDK (`clang`, `llc`) — 커밋 `63b30c97f608`
- Python 3.10 이상

```sh
export LLVM_PREFIX=/path/to/llvm-nightly-sdk
```

## 실행

```sh
# Greedy와 Flow를 만들어 호스트에서 바로 비교
python3 compile.py apple-m1 kernels/kernels.c --flow-root flow-direct
python3 compile.py amd64 kernels/kernels.c --flow-root flow-direct

# 목적 파일만 만들기
sh flow-direct/compile.sh my.c amd64 -o my.o

# 고정 객체 해시 검사
python3 flow-direct/verify.py flow-direct --quick
```

보드 대상은 `--device`와 함께 `--port`(Uno) 또는 `--openocd-board`(Cortex-M33,
ESP32-C6)를 넘깁니다. 자세한 내용은 `README.md`와 `flow-direct/README.md`를 보십시오.

## 주의

- 비교용 프로토타입입니다. 컴파일 시간은 최적화하지 않았습니다.
- 측정값은 기기와 부하에 따라 달라집니다.
