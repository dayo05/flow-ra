# Flow 수명 분할과 직접 배정

LLVM 메인 브랜치를 클론한 커밋 `63b30c97f6082ebf34b31bdd81bb50df7672b67b`의 소스로 검증한 24.0.0git 동결판이다. 대상은 AMD64(x86-64-v3), macOS Apple M1–M4, Uno R3, Cortex-M33, RV64GC, ESP32-C6다. 해당 LLVM 빌드의 도구와 개발 헤더 경로를 `LLVM_PREFIX`로 지정한다.

```sh
sh compile.sh test.c apple-m1 -otest.apple.o
sh compile.sh test.c amd64 -o test.amd64.o -DMODE=1
python3 verify.py
python3 verify.py --quick
```

`compile.sh`에서 대상 생략 시 AMD64를 사용한다. Clang 옵션은 소스와 대상 뒤에 추가하며 `-o`는 목적 파일 경로다. 기본 검증은 커널 모듈 5개 및 AMD64 함수 2,000개의 목적 파일을 새로 만들어 기준 SHA-256과 비교한다. 호스트와 MCU의 성능은 같은 LLVM 커밋의 기본 Greedy와 `-O3`로 비교했다.

Python 진입점은 LLVM SDK를 찾고 C++ 도구와 LLVM 플러그인을 캐시에 준비한다. 이후 컴파일 옵션 결정, 유량 탐색, 물리 배정은 C++에서 수행한다.

AVR 전용 경로는 함수 하나씩을 MIR에서 계획하고, 계획한 함수만 따로 내린 목적 파일과 나머지 함수를 기본 Greedy로 내린 목적 파일을 부분 링크(`ld.lld -r`)로 합친다. 그래서 모델이 다루지 못하는 함수(분기 있는 함수, 이미 스택 프레임이 있는 함수)는 **기본 Greedy와 바이트 단위로 같은 코드**가 되고, 이 단계에서 손해가 생기지 않는다. 부분 링크에는 `ld.lld`가 필요하다. `FLOW_AVR_LD_LLD`로 경로를 지정하거나 `PATH`, 또는 `llc` 옆에서 찾는다. 찾지 못하면 AVR 모듈 전체를 Greedy로 내린다. 최초 빌드는 호스트 C++17 컴파일러와 이 스냅샷의 LLVM 개발 헤더, 공유 라이브러리(`libLLVM.dylib` 또는 `libLLVM.so`)를 사용한다.

네이티브 이식 후 목적 파일 해시 검증을 전부 통과했다. Uno R3에서 Greedy와 Flow 펌웨어 각 7개를 다시 올려 검증했고 UART 검사와 사이클 측정 범위가 기존 기록과 일치했다. [이식 검증 기록](evidence/native-migration.json) · [Uno UART 재검증](evidence/uno-native-uart.json)

이 LLVM 커밋에서는 `llc`가 `-load`를 제공하지 않는다. 드라이버는 각 `llc` 프로세스를 시작할 때만 레지스터 할당기 플러그인을 로드해 옵션과 패스를 등록한다.

AMD64에서 분기 합류용 복사와 분기별 수명 분할을 고려해 불필요한 보존 레지스터 사용을 줄였다. 직선 블록에서 원본 메모리 읽기 비용을 평가할 때 기존 저장 명령의 밀도를 함께 본다. 랜덤 함수 2,000개를 두 차례 다시 측정했으며 두 회차 모두 기계어가 달라지고 1% 이상 느려진 함수가 0개였다.

[호스트별 집계](evidence/host-summary.csv) · [커널 7개 측정](evidence/host-seven-kernels.csv) · [랜덤 함수 2,000개 측정](evidence/host-random-2000.csv.gz) · [회귀별 비교](evidence/amd64-regression-deltas.csv) · [AMD64 실행 검증](evidence/amd64-oracle.log) · [AMD64 동일 바이너리 대조](evidence/amd64-a-a-control.log) · [ARM64 호출 규약 검증](evidence/macos-abi.log) · [ARM64 기계어 대조](evidence/arm64-corpus-equivalence.log)

Embench-IoT 19개를 두 MCU에서 그대로 돌리면 아직 Greedy보다 느리다. 최종 플래그에서 STM32H533은 사이클 기하평균 1.87% 늘고(12개 악화, 4개 개선, 3개 동일), ESP32-C6은 0.60% 늘었다(9개 개선, 9개 악화, 1개 동일). 동결 시점의 H533 7.08%와 C6 1.53%에서 줄어든 수치다. [Embench MCU 결과](evidence/embench-mcu.csv)

주요 원인은 두 가지이고 둘 다 측정으로 확인했다. 첫째, Thumb 백엔드가 값을 레지스터에 남기지 않고 스택에 내리는 결정이다. H533의 `edn`은 스택 접근이 91회로 Greedy의 10배였고 사이클이 28.8% 늘었다. 둘째, 로컬 주소 상수를 사용 지점마다 다시 만드는 결정이다. `qrencode`는 `@strinbuf`를 Greedy가 4회만 적재하는 반면 초기 Flow는 56회 다시 만들었다. `@strinbuf`는 전역 포인터라 값이 호출 사이에 바뀔 수 있어, 적재 결과를 네트워크의 한 점유 비용으로 접는 단일 상품 모델이 Greedy의 machine-CSE만큼 값을 오래 붙잡지 못한다.

같은 스택 슬롯을 반복해 되읽는 reload를 하나로 합치는 경로(`-flow-ra-retain-spill-reloads`)를 넣어 `nettle-sha256`을 12.52%에서 2.47%로, `aha-mont64`를 8.11%에서 5.45%로 낮췄다. RISC-V에서도 같은 병합이 동작해 `nettle-sha256`이 18.77%에서 2.65%로 줄었고 C6 기하평균은 1.53%에서 0.60%로 줄었다. 손으로 쓴 커널 7개의 개선(4.51%)과 이 결과는 모순이 아니다. 커널들은 루프 하나와 긴 수명 값으로 이루어져 유량 모델이 맞아떨어지고, Embench는 여러 함수와 분기로 수명이 끊긴다.

Uno R3에서 AVR 전용 배정을 검증했다. 기본 Greedy 대비 7개 커널의 사이클은 기하평균으로 7.56% 줄었고, STM32H533에서는 4.51% 줄었다. [MCU 커널별 결과](evidence/mcu-nightly-kernels.csv) · [Uno UART](evidence/uno-nightly-uart.json)

ESP32-C6는 타깃 레지스터 우선순위, 복사 비용, 충돌 재색칠과 재배정을 적용했다. 실물의 7개 커널에서 사이클은 기하평균 3.97% 줄었으며 코드 합계는 248바이트 줄었다. [ESP32-C6 커널별 결과](evidence/esp32c6-nightly-kernels.csv)

macOS Apple M1에서는 LNT를 Greedy와 나란히 돌렸다. 실행 시간은 기하평균 2.05% 짧아졌고(1,112개), 컴파일 시간은 29.9% 늘었다(290개). 앞선 측정에서 보이던 7%대 차이는 두 결함에서 나왔다. 첫째, 드라이버가 Darwin에도 `-ffreestanding`을 붙여 `pow`·`sincos` 같은 내장 함수 인식을 껐다. 둘째, 배치 탐색이 callee-saved 레지스터를 여는 비용을 순위에 넣지 않았다. 이 비용은 `spill_stores`로 보고되지 않아 기존 가드에도 걸리지 않았다. 두 항목을 고친 뒤 Dither는 7.3배에서 Greedy와 같은 수준으로 돌아왔다.
