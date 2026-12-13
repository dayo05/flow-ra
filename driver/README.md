# driver — FlowRA 레지스터 할당기 실험 작업 공간

> 압축/요약 이후에도 유효: 파이프(`|`), `&&`, `;`, `$(...)`, 백틱 금지. helper는 `/Users/dayo/RA/tools/ra-agent` 절대 경로만 사용.

## 실행 규칙 (필수, 최우선)

이 저장소에서 명령을 실행할 때 아래를 **항상** 지킨다. context 압축/요약 이후에도, 대화가 길어져도 동일하게 적용된다.

- **`|` 파이프를 절대 쓰지 않는다.** `cmd | head`, `2>&1 | tail`, `xargs` 파이프, 프로세스 간 파이프 등 어떤 형태도 금지. 파이프는 이 환경의 sandbox(`sandbox-exec: sandbox_apply: Operation not permitted`)를 즉시 깨뜨린다.
- **`&&`, `;`, `$(...)`, 백틱으로 명령을 연결하지 않는다.** `exec_command` 한 번에 helper 명령 하나만 넣는다.
- 출력은 `exec_command`의 `max_output_tokens`로만 줄인다. 필터링·집계가 필요하면 파이프 대신 `python3` 스크립트 안에서(또는 프로세스 치환 `< <(...)`) 처리한다.
- 빌드·평가는 항상 `/Users/dayo/RA/tools/ra-agent` 절대 경로로만 실행한다(`driver-build`, `eval`, `build`). 조회는 `../ra list`, `../ra report RUN_ID`, `../ra summary`.
- `exec_command`의 `workdir`는 `/Users/dayo/RA/driver`.
- 권한 상승 요청(`require_escalated`)은 금지. 권한 문제로 막히면 기존 `ra-agent` 경로로 복구하고, 계속 막히면 사유를 기록한 뒤 다음 케이스·보드로 진행한다.
- 보드가 점유 중이면(종료 코드 75) 잠금을 건드리지 않고 다른 보드/분석으로 넘어간다.

## 편집 범위

- `native/FlowRA.cpp`와 인접 헤더: 할당기·비용 네트워크
- `presets.json`: H533·ESP32-C6 평가 기본 옵션

벤치마크 이름별 예외 처리와 공통 컴파일 옵션 조정은 금지. 한 실험에서는 가설 하나만 바꾼다.

## 최근 전체 실측

보드별 요약, 실행 ID, 각 케이스의 Greedy와 Flow 사이클은
[2026-12-13 측정 결과](BENCHMARKS.md)에 정리했다. H533과 C6에 적용한 컴파일 옵션과
각 할당기 옵션의 의미, 적용 조건은 [보드별 옵션 설명](FLAGS.md)에 있다.
아래의 이전 실험 기록은
각 절에 표시된 당시 드라이버와 옵션 기준이다.

## 참고: Greedy는 정렬을 어떻게 처리하는가 (LLVM 19 소스 확인)

- `llvm/lib/CodeGen/RegAllocGreedy.cpp`에는 **정렬 관련 코드가 전혀 없다.** 할당기는 명령 주소/배치를 보지 못한다. Greedy의 비용은 spill weight, `calcGlobalSplitCost`(블록 빈도 기반), `CostPerUse`뿐이다.
- 정렬은 할당 이후 `MachineBlockPlacement::alignBlocks()`가 담당한다. `TLI->getPrefLoopAlignment(L, ChainBB)`가 1이면 아무것도 하지 않고, 콜드 블록(진입 빈도 20% 미만)도 건너뛴다. 패딩 상한은 `TLI->getMaxPermittedBytesForAlignment()`(기본 `MaxBytesForAlignment`)로 제한된다.
- RISC-V는 `RISCVTuneInfo`에서 `PrefFunctionAlignment = 1`, `PrefLoopAlignment = 1`이 기본값이다. 즉 ESP32-C6/GENERIC 타깃은 **루프 정렬을 하지 않는다.** `--align-all-functions=N`/`--align-all-nofallthru-blocks=N`은 명시적으로 줘야만 동작한다(`tools/ra.py`가 공통 llc 옵션으로 거부하므로 helper 경유로는 쓸 수 없다).
- 실측 근거(`research/work/bench-extra/RECORD.md`): C6 `anagram`은 1명령 차이로 hot loop가 32B fetch 경계를 넘어 +10.82%였는데, 32B 정렬 강제만으로 −0.17%가 됐다. 코퍼스 전체도 +0.094% → −0.105%. H533(Thumb)은 같은 프로그램이 +1.31%로 민감도가 훨씬 낮다.
- 결론: 정렬 손실은 **할당기 비용식으로 고칠 수 없다.** 비용식이 모델링할 수 있는 것은 "명령이 fetch 워드 경계를 걸치는가"뿐이고, 그것이 `RISCVFetchCosts.h`의 `slots` 계산이다. 텍스트가 Greedy와 동일한데도 느린 케이스(`stringsearch1`, `bs` 일부)는 배치/정렬 문제이므로 cost factor로는 접근 불가로 기록한다.

## 실험 기록: 2026-12-12 오후 (기각된 가설들)

기준 상태: native/RISCVFetchCosts.h slots 모델 + presets.json c6 riscv-fetch-cost=18 (드라이버 해시 57d997adb1c6).

| 가설 | 변경/플래그 | 결과 | 판정 |
|---|---|---|---|
| 정렬 손실을 비용식으로 회복 | local-order=false (H533) | fdct +7.46 -> -1.93, 그러나 ud +16.05, slre +7.51 | 기각 (전역 순서 변경) |
| callee-saved 개설 비용 | callee-open-cost=3 (H533 Embench) | huffbench +5.11 | 기각 |
| Thumb 저번호 우선 완화 | thumb16=false (H533 ud) | +12.89 (기준 +12.38) | 기각 |
| 단일 블록 루프 carry 가격 | loop-carry-min-blocks=1 | 정적 -4 명령, 사이클 무개선 | 기각 |
| 동적 spill 가격 | price-dynamic-spills (+정규화) | ud 정적 +9, fdct 무변화 | 기각 |
| Thumb remat 단가 | price-thumb-remat-units | ud 정적 +6 | 기각 |
| 루프 헤더 copy 이득으로 자유 홈 정렬 | tryTargetAssign fallback에 loopGain 추가 | ud +12.38 -> +12.29 (노이즈), 정적 +3 명령 | 기각 |
| loop-carried/invariant 값에 callee-saved 우선 | tryTargetAssign에 hotLoopResidents 규칙 | ud +13.31 | 기각 |
| RISC-V fetch 설정 상향 | riscv-fetch-cost=19/20/22/23/25 | stringsearch1 +2.7%, bs 최대 +9.1% 바이트 | 기각 |
| RISC-V 3-op을 압축 2-주소로 접기 | joinCompressedOperands (fetch>=21) | 전 케이스 바이트 무변화 (같은 슬롯 간섭으로 이동 불가) | 기각 |
| LoopResidency 세부 조합 | loop-residency + additional/owned (H533 ud) | +30.56 | 기각 |
| remat 단가 + 주소창 해제 | price-thumb-remat-units + address-windows=false (H533 ud) | +14.89 (재적재 148->122인데도) | 기각 |

ud(H533)는 ludcmp 안에서 x/base 주소가 매 반복 ldr [sp]로 복원되는 형태이며,
정적 명령 증가(+2.5%)에 비해 사이클 손실(+12%)이 커서 배정 규칙 자체를 바꾸지 않는 한
플래그 범위에서는 회복되지 않는다. fdct는 local-order=false로 Greedy와 동일해지지만
같은 변경이 ud/slre를 악화시켜 벤치마크별 예외 없이는 쓸 수 없다.

## 실험 기록: 2026-12-12 밤 (추가 기각)

| 가설 | 변경/플래그 | 결과 | 판정 |
|---|---|---|---|
| RISC-V fetch recolor 2회 반복이 압축 크기를 더 줄인다 | riscv-fetch-second-pass (신규 코드) | stringsearch1/sglib-arrayheapsort/bs 정적 명령.spill 무변화 | 기각 (코드 되돌림) |
| 가중 eviction 트래픽 정규화가 nettle-sha256 회귀를 없앤다 | normalize-dynamic-evictions (C6) | nettle 단독 +3.69에서 +3.06이나 embench geo -0.168에서 +0.217, slre +4.79 새 회귀 | 기각 |
| Thumb 다중 블록에도 저번호 우선을 넓힌다 | thumb-local-order-blocks=2 (H533) | ud 146에서 153, fdct 72에서 85, slre 121에서 131 재적재 증가 | 기각 |
| loop-carry 임계 빈도를 낮춰 miniz 재적재를 줄인다 | loop-carry-min-frequency=8 (H533) | miniz 764에서 648 재적재지만 ud +12.38에서 +15.21, miniz cycle +4.81 | 기각 (ud 악화) |
| loop-carry 단가/실행/최소블록 조정 | loop-carry-units=2, -recurrences, -executed, -min-blocks=1 | ud/slre/fdct 사이클 무개선, miniz는 악화 | 기각 |
| commit-gaps 재활성 | -flow-ra-commit-gaps (H533) | ud 무변화, ndes 재적재 42에서 60 | 기각 |

### 확인된 사실 (정렬.SSA)
- 정렬: Greedy(RegAllocGreedy)에는 정렬 코드가 전혀 없다. 정렬은 할당 후 alignBlocks가 담당하고 RISC-V/Thumb 모두 PrefLoopAlignment=1(루프 정렬 안 함)이 기본이다. 따라서 정렬 손실은 cost factor로 못 고친다.
- SSA 재적재 제거: ud(ludcmp)의 ldr[sp] 146개 중 같은 레지스터가 값을 아직 들고 있는 단순 중복은 4개뿐, 126개는 실제 clobber 후 재적재다. machine vreg 이후 reload는 값을 살아있게 유지하는 것과 같은 용량 제약이라 SSA만으로 지울 수 없다(재물화 가능한 상수/주소만 예외, 이미 기각됨).
- stringsearch1/bs류 C6 잔차는 명령 수는 같고 Flow가 압축 레지스터(x8-x15) 대신 x16 이상을 골라 4바이트 인코딩이 늘어난 폭 문제(8바이트)다. mode-18 모델이 swap/compress를 시도하지만 이 함수에서는 이득이 없어 남는다.

## 실험 기록: 2026-12-12 심야 (분류 완료)

기준 드라이버 57d997adb1c6. 두 보드 모두 기하평균에서 Greedy보다 우세(C6 -0.325%, H533 -0.748%). 남은 +3% 초과분을 원인별로 분류:

- 배치/정렬형(할당기 비용식으로 못 고침): C6 adpcm_dec, adpcm_enc(둘 다 spill 0, 명령 수 동일 이하, Flow가 오히려 작은 코드), miniz/trio-snprintf(Flow 코드가 Greedy보다 작은데 느림). H533 miniz 등. 근거: allocator는 정렬을 못 보고 alignBlocks가 사후 처리(RISCV/Thumb PrefLoopAlignment=1).
- 인코딩 폭형(RVC/Thumb 16비트 손실): C6 bs(slli dest가 x16+라 c.add 2B 대신 4B로 바뀌어 hot loop가 2B 밀림), stringsearch1(+24B), dijkstra(+56B), statemate(+36B). 비용식이 swap/compress를 시도하지만 이 함수들은 이득 없음.
- 진짜 할당 회귀: H533 ud(+12.38)만 남음. ludcmp에서 인자 n이 caller-saved에 배정돼 hot loop마다 [sp,#76] 재적재. Greedy는 r9(callee-saved) 유지. Flow는 r4-r11을 이미 다른 값이 점유해 n이 callee-saved를 못 얻음. evict-retry/target-priority/order-by-traffic/local-order/multiblock-callee-first 등 플래그는 모두 실패(기록 참조).

## 실험 기록: 2026-12-12 심야 2 (추가 기각, 분류 확정)

- order-global-by-absolute-traffic (신규 코드, H533 BEEBS 전체 80): geo -0.115 -> -0.064 이지만 ud +12.38 -> +15.26(+10% 초과), miniz 5.07 -> 5.94, bubblesort 새 5.28. over3 6 -> 5. 상한 초과라 기각 (코드 되돌림, 57d997adb1c6 복귀).

- riscv-fetch-cost=1 (압축 인코딩만 가격, C6 BEEBS 전체 80): stringsearch1 9.39 -> 0.12, fdct -6.16, tarai -3.86 로 좋아지지만 huffbench +7.19, sglib-queue +6.54, sglib-arrayheapsort +6.14, ctl-string +4.77 새 회귀, geo -0.113 -> +0.335. 기각.
- RVC pair 압축을 블록 첫 명령이 아니라 모든 명령에서 시도 (신규 모드 31/32 코드): 정적 바이트 무변화 또는 악화(dijkstra +40B). 기각 (코드 되돌림).
- riscv-fetch-cost=2 (진입 페이즈만): bs +14.69. 기각.

- riscv-fetch-cost score를 {fetch, bytes, size}에서 {bytes, fetch, size}로 바꾸는 신규 모드 41: 정적 바이트는 9개 케이스 모두 감소(stringsearch1 -28B, miniz -636B, dijkstra -32B)했지만 bs +16.16, huffbench +8.23, sglib-queue +6.15, ctl-string +4.75 로 사이클 회귀. fetch 슬롯 비용을 무시하면 안 됨을 확인. 기각 (코드 되돌림).

- fetch 슬롯 중복 계산 수정 (신규 모드 42, 32비트 명령이 offset%4==2에서 이전 16비트 명령과 같은 워드를 두 번 세던 것): 정적 바이트는 10개 케이스 모두 동일 또는 감소(무회귀)였지만 사이클은 stringsearch1 +10.04, bs +14.69, huffbench +8.51, sglib-queue +6.54, ctl-string +4.76 로 회귀. 정적 바이트 개선이 사이클 개선으로 이어지지 않음을 재확인. 기각 (코드 되돌림, 57d997adb1c6 복귀).

- loop-residency (H533 ud) 실측: ud 재적재 148->124지만 명령 1046->1102, 사이클 ud +12.38->+15.35, miniz +8.16. 기각.
- riscv-fetch-cost=22 (C6 인코딩 우선 케이스 8개): 사이클 기준 모드18과 완전 동일(정적 바이트도 동일). 모드 변경 무효.
- drop-overwritten-spills / forward-reread-copies / forward-rereads-across-edges / forward-spill-aliases / recolor-reload-windows: ud 재적재 148 불변. SSA식 중복 제거 여지 없음 재확인.
- tiered-flow: ud 무변화.
- 분류: C6 adpcm_dec/enc, H533 fdct는 spill 0 또는 코드 크기 더 작음 -> 배치/정렬형. H533 ndes/miniz, C6 dijkstra/statemate/stringsearch1은 인코딩/할당형이지만 폭이 작음. H533 ud만 큰 할당 회귀.

- price-call-survival=1 (H533 ud,fdct,miniz,slre,ndes,aha-mont64): ud 146 to 145, ndes 1382 to 1352 reloads, but cycles slre +14.49, ud +13.22, geo +6.90. rejected.

- fetch term weight 0.5 (new mode 50, C6 10 cases): bs +14.69, huffbench +8.62, sglib-queue +6.54, geo +3.80. Lowering the fetch weight reproduces the phase-disabled regressions. rejected (reverted, 57d997adb1c6).

- C6 with order-global-by-spill-traffic (8 over-3 cases): stringsearch1 9.39 to 4.93, sglib-arrayheapsort 5.40 to 4.79, expint 3.60 to 0.04, miniz 3.32 to 3.15, statemate 3.21 to 0.10, but bs 4.41 to 11.75 (+10 cap). rejected, presets unchanged.

## 실험 기록: 2026-12-12 심야 3 (SSA 재적재 검증 + 신규 기각 3건)

기준 드라이버 57d997adb1c6 유지(모든 실험 후 되돌림 확인).

### SSA 재적재 제거 가능성 실측
- ud(ludcmp) Flow asm의 ldr [sp] 154개를 블록별로 "슬롯 값이 아직 어떤 레지스터에 있는가"로 추적:
  같은 레지스터 재적재 1개, 다른 레지스터로의 이동 대체 9개, 나머지 144개는 실제 clobber 이후 재적재.
  즉 재적재의 99%는 SSA 중복이 아니라 용량 부족의 결과다.
- 기계 수준 vreg는 two-address lowering 이후 비SSA이고, reload 제거 = 값을 레지스터에 계속 살림 = 같은
  용량 제약. 재물화 가능한 상수/주소만 예외인데 이미 기각됨(drop-overwritten/forward-rereads 계열 전부 ud 148 불변).
- 결론: "SSA니까 재적재를 그냥 빼면 된다"는 성립하지 않는다. 줄이려면 배정 자체를 바꿔야 한다.

### 신규 기각
| 가설 | 변경 | 결과 | 판정 |
|---|---|---|---|
| 루프 밖 정의 불변값도 loop-carry 가격에 넣으면 ud가 개선된다 | 신규 `flow-ra-loop-carry-invariants` (preheader 정의 + 다중 블록 read) | ud 1046/148/52 -> 1057/149/56 (정적 악화), fdct 무변화 | 기각 (코드 되돌림, 55a65aaf3815 -> 57d997adb1c6) |
| H533에도 dynamic spill 가격을 켜면 entry 불변값이 callee-saved를 얻는다 | `flow-ra-price-dynamic-spills` (H533) | ud 143 reload지만 1054 insn, 실측 +12.38 -> +13.31 (run 20261212-230719-h533-c200ab36a3) | 기각 |
| Thumb16 인코딩 선호를 끄면 ud의 재적재가 줄어 사이클이 개선된다 | `flow-ra-thumb16=false` (H533) | 정적 1040/142/48로 개선이나 실측 +12.38 -> +12.89 (run 20261212-230615-h533-aee919eb12) | 기각 (정적 개선이 사이클로 이어지지 않음) |

### C6 정적 스크린(기각, 실측 불필요)
- stringsearch1/bs/huffbench/sglib-queue에 split-riscv-call-free-partial-homes, replan-cfg-spill-windows,
  split-call-free-loop-regions: 바이트 무변화 또는 악화(stringsearch1 6864->6872).
- price-call-survival=1: stringsearch1 6864->7096, bs 1444->1524 (전면 악화).

- replan-spill-regions (H533 6 cases): miniz +5.07 -> +4.80 (good) but ud +12.38 -> +16.56,
  slre +3.37 -> +7.32, fdct +7.46 -> +4.37, ndes +3.16 -> +3.39, geo over the 5 measured +7.07.
  Far over the +10% cap. rejected (run 20261212-231125-h533-4ffd53d08c, run 20261212-231105-h533-b538195698).

## 실험 기록: 2026-12-13 (파이프라이닝 가설 기각 + mca 분해)

기준 드라이버 57d997adb1c6 유지. 사용자 질문 "Flow 회귀가 명령 스케줄링(파이프라이닝) 문제 아닌가?"를
`llvm-mca --mtriple=thumbv8m.main-none-eabi --mcpu=cortex-m33`로 검증. Cortex-M33 모델은 Dispatch Width 1,
단일 M4Unit이라 IPC 상한이 1.0이다(인오더, 스케줄러가 숨길 수 있는 여지가 거의 없음).

| 루프(ud.ludcmp) | Flow insn/cyc | Greedy insn/cyc | 비고 |
|---|---|---|---|
| depth-3 내적 루프 (.LBB1_18 / .LBB1_31) | 16 / 1601@100it(16.01) | 16 / 1601(16.01) | 명령 시퀀스 완전 동일(레지스터 이름만 다름). IPC=0.94, 스톨 없음 |
| depth-2 축소 루프 (.LBB1_7 / .LBB1_17) | 16 / 1701(17.01) | 16 / 1701(17.01) | 역시 완전 동일, IPC 동일 |
| depth-1 행렬 루프 (.LBB1_90 / .LBB1_92) | 18 / 1901(19.01) | 18 / 2101(21.01) | 여기서는 Greedy가 더 느림(인루프 ldr [sp,#80] 1개 추가). Flow 우세 |

### 1차 결론(아래 정정으로 대체됨)
- 파이프라이닝/스케줄링 손실 아님. 뜨거운 depth-3/depth-2 내적 루프는 바이트 동일, mca 사이클 동일.
- M33 모델은 Dispatch Width 1이라 로드-사용 거리로 숨길 stall 자체가 거의 없다.


### 정정: 실제 회귀 지점은 depth-2 래치(.LBB1_15)다 (mca 타임라인 확정)
위 depth-1 측정은 루프 본문 일부만 잘라 비교한 것이라 오해를 낳았다. 정확히 같은 경계로 다시 재면:

| 블록(ud.ludcmp) | Flow insn/cyc | Greedy insn/cyc |
|---|---|---|
| depth-2 래치/백엣지 (Flow .LBB1_15 / Greedy .LBB1_28) | 16 insn / **2201@100it = 22.0 cyc/iter** | 13 insn / **1401@100it = 14.0 cyc/iter** |

- mca 타임라인(1 iter): Flow 16 insn이 23 cycle. 매 iteration마다 ldr [sp] 5개 + str [sp] 2개를
  반복한다. Greedy 같은 블록은 ldr [sp] 3개 + str 1개로 14 cycle.
- 즉 +9 cycle/iteration. ud 전체 델타 +24,297 cycle ÷ 9 ≈ 2,700 iteration으로, ludcmp 외부 스윕
  (n=20, 호출부에서 여러 번)과 정확히 맞는다. **이 래치가 ud 회귀의 전부다.**
- 원인: depth-2 루프의 induction/포인터 변수(`[sp,#84]`, `[sp,#72]`, `[sp,#76]`, `[sp,#88]`, `[sp,#60]`)가
  레지스터가 아니라 spill 슬롯에 살아 매 trip마다 +160 갱신 후 다시 store한다. Greedy는 같은 값을
  callee/loop-carry 레지스터에 붙여 유지한다.
- 뜨거운 depth-3 내적 루프는 양쪽이 바이트 동일(16 insn, 16.01 cyc)이므로 여기 손실은 없다.
- 결론: 파이프라이닝/스케줄링 stall이 아니라 **루프 캐리(induction) 값이 레지스터를 못 잡고 슬롯에
  왕복하는 할당 문제**다. loop-carry 가격이 이 두 블록 리커런스를 충분히 비싸게 못 매겨서 생긴다.

### 신규 기각: loop-carry 가격 방향 3종 (ud, run 기록)
가설: "depth-2 래치 induction 슬롯 왕복이 loop-carry 가격 부족 탓이니 가격을 올리면 레지스터로 올라온다."
결과는 정반대였다.

| 변경 | run ID | ud 결과 | 판정 |
|---|---|---|---|
| `-flow-ra-loop-carry-units=4` (가격 4배) | 20261213-001425-h533-98e5afac91 | +13.310% (baseline +12.383) | 기각 (악화) |
| `-flow-ra-loop-carry-min-frequency=4` (임계 완화) | 20261213-001534-h533-89ba60a492 | +15.212% | 기각 (악화) |
| `-flow-ra-loop-carry=false` (가격 끔) | 20261213-001641-h533-8f107615eb | +14.609% | 기각 (악화) |

- 양방향 모두 baseline(+12.383%)보다 나빴다. 즉 loop-carry 가격은 ud에 대해 이미 국소 최적으로 작동 중이고,
  문제는 "가격이 부족"이 아니라 **레지스터 용량 자체**(r4-r11이 entry 상수/포인터로 이미 참)다.
- 가격을 올리면 entry 상수/주소까지 callee-saved로 끌어와 induction이 더 밀려나고, 끄면 induction이
  그대로 슬롯에 남는다. 어느 쪽도 래치 재적재를 줄이지 못한다.

### 신규 기각: 캐시/재물화 방향 (ud)
| 변경 | run ID | ud | 판정 |
|---|---|---|---|
| `-flow-ra-cache-outer-loop-spills` (비최내곽 루프 spill 캐시) | 20261213-001946-h533-e8196d816a | +12.383% (baseline과 바이트 동일, 무효) | 기각 (no-op; 초기 preheader store 없는 induction 슬롯은 캐시 대상 아님) |
| `-flow-ra-price-thumb-remat-units` (entry 주소 remat을 명령 수로 비싸게) | 20261213-002133-h533-5731fde34d | +12.661% | 기각 (미세 악화) |

### ud MIR 실측 (print-after=project-flow-ra로 확정)
- depth-2 래치에 induction 포인터 2개가 슬롯에 산다: `%stack.29`, `%stack.30`.
  진입 전 1회 store(bb.16 `t2STRi12 %1276 → stack.29`, `%1279 → stack.30`) 후, 매 depth-2 trip마다
  `ldr stack.N → t2ADDri 160 → str stack.N` (MIR 10680B/10704B/10708B, 10776B/10784B/10792B).
- 이 슬롯들은 preheader store가 아니라 **루프 안(bb.16)에서 정의**되므로 cacheMutableLoopSpills의
  "preheader 초기 store" 조건에 걸리지 않고, def/use가 같은 래치 블록이라 loop-carry 최소블록(2)도 못 넘는다.
- 프롤로그 push는 r4-r11 전부(r4..r11,lr) 사용 = callee-saved 8개 만석. entry 상수 movw/movt 2개가 이 은행을
  차지해 induction 포인터가 밀린다. 그래서 가격 레버(units/min-freq/loop-residency/remat)가 전부 역효과/무효.

## 세션 3 후속 (2026-12-13 02:00~)

드라이버는 `a7ce98bedcbd` (baseline `57d997adb1c6` + 게이트된 `-flow-ra-cache-thumb-loop-spills` 3줄, preset에는 미포함).
모든 수치는 같은 preset·공통 옵션에서 `ra-agent eval`로 측정했고, delta는 Greedy 대비 %다.

| 가설 | 변경 | run ID | 8-case geo | 판정 |
|---|---|---|---|---|
| spill reload를 앞 슬롯으로 | `spill-reload-lead=2` | 20261213-014558-h533-495909e7e0 | **−1.136%** (base −0.613) | **채택 후보** |
| 동일 (C6 무영향 확인) | 위 + c6 stringsearch1/sglib-arrayheapsort | 20261213-014834-c6-5ff725acb8 | 9.388/5.398 그대로 | 안전 |
| prologue 개설 비용(일반 경로) | `callee-open-cost=2` | 20261213-014957-h533-f38c49ed87 | −0.640% (ud 불변) | 기각 (no-op) |
| Thumb 크로스블록 루프 캐시 | `cache-thumb-loop-spills` | 20261213-015123-h533-ee0c4ed4b0 | −0.641% (ud 불변) | 기각 (ud 캐시 0건) |
| reload lead + local-order | `local-order=false` + lead=2 | 20261213-015331-h533-2eec7701bb | −1.785% (ud +16.09, slre +6.53) | 기각 (ud 악화) |
| 짧은 인코딩 선호 해제 | `thumb16=false` | 20261213-015623-h533-f98afd468e | 5-case 전부 악화 | 기각 |
| 첫 callee-save 비용 상향 | `first-callee-save-cost=256` | 20261213-015726-h533-01fac6e4ae | ud 불변 | 기각 (no-op) |
| 루프 내 정의도 residency 후보로 | `loop-residency` + `loop-owned-residency` + `loop-carry*` | 20261213-020257-h533-97a9565e13 | fdct +94.7, ud +30.6 | 기각 (대참사) |
| loop-carry 단가 하향 | `loop-carry-units=0.5` | 20261213-020540-h533-986de0472e | ud 불변 | 기각 (no-op) |
| address window + lead | `price-thumb-address-windows=false` + lead=2 | 20261213-020733-h533-bcd3b1efc1 | ud +15.12 | 기각 |

- `spill-reload-lead=2`는 튜닝에 안 쓴 H533 10케이스에서도 geo −0.537%, 최악 +2.16%(qsort)로 +3% 이내 (run `20261213-020019-h533-52a603769d`).
- 단 `ud`(+12.4%)와 C6 `stringsearch1`(+9.39%)은 이 레버로 바뀌지 않는다.

### ud 진단 보강 (이번 세션)
- `-flow-ra-report-functions=ludcmp` 집계: `gap_flow_plans=0`, `cached_loop_reloads=0`, `loop_residency_*=0`.
  즉 ud의 래치 슬롯은 gap plan·루프 캐시·residency 어느 모델에도 잡히지 않는다. depth-1 루프의
  `%stack.29/%stack.30`는 **스필러가 만든 loop-carried 업데이트**(`ldr→add→str`, def/use 같은 블록)라
  원본 interval이 없고, preheader 초기 store도 없어서 cacheMutableLoopSpills의 후보 조건을 만족하지 못한다.
- `ludcmp`에는 실제 호출이 없고 r0–r3/r12는 래치에서 비어 있다. 용량 부족이 아니라 Flow가 caller-saved
  뱅크에 loop-carried 값을 붙이지 않는 **배치(cost) 문제**다.
- C6 `stringsearch1`: Flow text 1230B vs Greedy 1206B, spill store/reload 0. 텍스트 시퀀스 차이가 아니라
  16바이트 이동으로 인한 fetch 경계/정렬 효과 → 할당기 비용식으로 고칠 수 없음(README 상단 정렬 절과 동일 결론).

## 세션 4 (2026-12-13 02:40~03:10): lead=3 채택, 최종 판정

드라이버 `661bfab37494` = baseline `57d997adb1c6` + 게이트된 `-flow-ra-cache-thumb-loop-spills`.
`presets.json` H533에 `-flow-ra-spill-reload-lead=3` 추가(34 flags). preset만으로 재측정해 수치 동일 확인
(run `20261213-025215-h533-43a8623ba3`: ud +12.336, fdct +4.061, miniz +5.220, slre +2.189, ndes +3.095,
aha-mont64 +4.214, tarai −27.704, nettle-des −6.529, geo −1.137).

### H533 lead=3 전체 suite (preset 반영 전후 동일)
| suite | run | n | geo | over3 |
|---|---|---|---|---|
| BEEBS | 20261213-021636-h533-fb6c9920ee | 80 | −0.153% | 3 (ud 12.34, miniz 5.22, aha-mont64 4.21) |
| TACLe | 20261213-022942-h533-134c416d71 | 49 | −1.608% | 0 (최악 susan +2.63) |
| Embench | 20261213-024352-h533-556fbe01e5 | 19 | −1.358% | 0 (최악 aha-mont64 +2.64) |

### 신규 기각 (이번 세션)
| 가설 | 변경 | run ID | 결과 | 판정 |
|---|---|---|---|---|
| hot live-out def 분리 | `split-hot-live-out-defs` | 20261213-024223-h533-81d47369c7 | 8케이스 baseline과 동일(geo −0.613) | 기각 (no-op) |
| evict-retry 비활성화가 miniz/aha 재적재를 줄인다 | `evict-retry=false` | 20261213-030516-h533-eed4645cf6 | geo −1.137 → **+14.735**; nettle-des +111.6, fdct +30.9, aha +22.9, ud +15.7 | 기각 (대참사) |

### 남은 두 케이스의 성격 (수정 불가로 결론)
- `ud`(+12.3): depth-2 래치 induction 포인터 2개가 슬롯 왕복. Greedy는 r8 같은 callee-saved에 유지,
  Flow는 슬롯. `ludcmp`에 호출 없음, r0–r3/r12 비어 있음 → 용량이 아니라 caller-saved 뱅크에
  loop-carried 값을 배치하지 않는 비용 문제. 가격/캐시/residency/remat/evict/lead 전 레버가 무효 또는 악화.
- `miniz`(+5.2)·`aha-mont64`(+4.2): Flow 재적재 780/36 vs Greedy 443/21. miniz는 evict-retry·replan·
  share-dominated 등을 끄면 재적재가 줄지만 다른 케이스가 붕괴(위 표). 단일 전역 스위치로 분리 불가.
- C6: 모든 BEEBS 케이스가 spill store/reload 0. 델타는 **RVC 레지스터 홈 선택**이다. 예: stringsearch1
  Greedy는 루프 포인터를 `a1`(x11, 압축 가능)에, Flow는 `a6`(x16, 4바이트)에 배치 → 사용 3회 × +2B = +8B.
  object 4바이트 명령 수는 Greedy=Flow로 동일(369/369), 텍스트 크기 스크린은 이 차이를 못 본다.
  RVC recolor는 hot-first 단일 스윕이라 홈 교환이 지역 최적에 갇힌다.

### 세션 4 추가 기각 (C6 RVC 홈)
| 가설 | 변경 | run ID | 결과 | 판정 |
|---|---|---|---|---|
| RVC recolor 단일 스윕이 지역 최적에 갇힌다 | `riscv-fetch-rounds` 2~4회 (신규 코드) | 정적만 | 2회차부터 바이트 무변화(stringsearch1/dijkstra/statemate 전부 r2=r1) | 기각 (이미 수렴, 코드 되돌림) |
| 압축 홈 회전이 caller-saved(x8–x15)까지 봐야 한다 | `riscv-fetch-permute-all-groups` (신규 코드) | 20261213-031419-c6-542c7eb238 | 정적 −4B지만 실측 bs 4.41→8.81, stringsearch1 9.39→9.55, sglib 5.40→5.19 | 기각 (배치 민감, 코드 되돌림) |

- C6은 object 4바이트 명령 수가 Greedy와 동일(예 stringsearch1 369=369)한데 텍스트만 +8B다.
  즉 명령 선택/개수 문제가 아니라 **레지스터 번호 압축성** 문제이고, 수 바이트 이동에도 사이클이
  ±5% 흔들린다(bs −4B에서 +4.4% 추가 악화). 비용식으로 안정적으로 맞출 수 없다.

### 세션 4 추가 기각 (C6 loop-residency / H533 replan)
| 가설 | 변경 | run ID | 결과 | 판정 |
|---|---|---|---|---|
| C6에서 loop-residency가 wide(x>=16) 홈을 늘려 압축을 해친다 | `-flow-ra-loop-residency=false` (C6 over-3 8케이스) | 20261213-031931-c6-085fd7d75a | miniz 3.32→0.85, trio 3.13→0.82 좋아지지만 8케이스 geo +4.47→+3.86 | 부분 개선, 전체 확인 |
| 동일 (C6 BEEBS 전체 80) | 위 | 20261213-032036-c6-1353c84fa9 | geo −0.113→**+0.222%**, fdct **+26.01%**, edn +4.51, stringsearch1 9.39 유지 | 기각 (fdct 대회귀) |
| spill window 재계획이 miniz/aha 재적재를 줄인다 | `-flow-ra-replan-spill-windows=false` (H533) | 20261213-031757-h533-c640b9edb7 | geo −1.137→−1.462(개선)지만 ud +12.34→+13.59, slre +2.19→+3.04 | 기각 (ud 악화) |
| reload lead 상향 | `spill-reload-lead=5` | 20261213-033714-h533-5bef427aab | aha 4.21→4.05, ndes 3.10→2.85지만 fdct 4.06→5.08 | 기각 (fdct 악화) |
| Thumb remat 단가 (lead=3 위에서) | `price-thumb-remat-units` | 20261213-033924-h533-780c2a70ee | ndes 정적 −37, miniz −57 명령이나 ud +12.34→+12.99, fdct +4.06→+5.03, geo −1.137→−0.969 | 기각 |

### 최종 preset 검증 run (측정치는 preset만 적용, `--flow-opt` 없음)
- H533 BEEBS 80: 20261213-035216-h533-502f02ab37
- H533 TACLe 49: 20261213-034049-h533-f79342d287 (geo −1.608%, over3 0; mpeg2는 Greedy 이미지가 SRAM 11080B 초과로 링크 실패 — 할당기와 무관한 기존 조건)
- H533 Embench 19: 20261213-024352-h533-556fbe01e5 (geo −1.358%, 최악 aha-mont64 +2.638%)

### 최종 판정 (세션 4 종료 시점, 목표 +3% 기준)
- fetch term weight (신규 cl::opt `flow-ra-riscv-fetch-weight`, mode18 유지) C6 over-3 8케이스: w=1 기존과 동일,
  w=0.5/2 정적·실측 동일, w=0 정적상 stringsearch1 -4B/bs -4B/sglib -8B/statemate -8B 개선이지만 실측 bs
  +4.41 -> +16.16 (bs 31,621), sglib +5.24, geo +3.81. 기존 "weight 0.5 기각"과 같은 방향. 기각 (코드 되돌림,
  드라이버 661bfab37494 복귀, run 20261213-050321-c6-2b7d10e2dd).
- H533: BEEBS 80 geo −0.153%, TACLe 49 geo −1.608%, Embench 19 geo −1.358%. over-3는 BEEBS 5개
  (ud 12.34, miniz 5.22, aha-mont64 4.21, fdct 4.06, ndes 3.10). 기존 preset(lead 없음) over-3 6개 대비 감소.
- C6: BEEBS 80 geo −0.113%, TACLe 50 geo −0.723%, Embench 19 geo −0.168%. over-3는 BEEBS 8개
  (stringsearch1 9.39, sglib-arrayheapsort 5.40, bs 4.41, expint 3.60, dijkstra 3.45, miniz 3.32,
  statemate 3.21, trio-snprintf 3.13), TACLe 3개(adpcm_dec 5.21, adpcm_enc 5.17, jfdctint 3.17),
  Embench 2개(xgboost 4.66, nettle-sha256 3.69). 전부 spill 0건의 RVC/배치 효과.
- 목표(+3% 이내)는 두 보드 모두 미달. H533는 5/80, C6는 13/149가 초과.

## 실험 기록: 2026-12-13 세션 6 (ud 재진단 + 3건 기각)

### ud 원인 정정 (기존 "r6/r8/r9 유휴" 가설 철회)
- Flow asm(`c_ud_flow.s`) depth-3 내부 루프(.LBB1_27)는 r2-r12 전부 사용, 유휴 callee-saved 없음.
  프레임도 양쪽 동일 `push.w {r4-r11,lr}`. 즉 callee-save 노드 부족이 아니다.
- 실제 차이는 주소 형태다. Flow는 유도 포인터 3개(`%984/%985/%986` = @a 기준 base)를 레지스터에
  유지하며 8B `ldrd`를 4B `ldr` 2개로 쪼갠다(`ldrd r7,r2,[r5,#80]` -> `ldr r7,[r5,#80]` + `ldr r0,[r5,#88]`
  + `str r0,[sp,#96]`/reload). Greedy는 같은 ldrd 2개를 유지하고 16명령, Flow는 22명령.
- MIR(`ud_preflow.txt` bb.30)에서 `%519=%657+%985`, `%520=%657+%985`, `%530=%657+%984`가
  루프 안에 이미 3개 ADDrr로 존재. `ldrd` pair를 살리려면 짝 레지스터 인접 배정이 필요한데
  FlowRA에는 pair/ldrd 비용 노드가 없고, 유도 포인터를 스택으로 내리면 ldrd가 깨진다.
- `arm64LinkRegister`(x30) 대응 실험의 전제였던 "이미 지불한 callee-saved 뱅크에 carry 값 배정"은
  ud에서 성립하지 않음(뱅크가 이미 포화). 노드 추가가 아니라 주소 materialization 문제.

### 신규 기각
| 가설 | 변경 | 결과(run) | 판정 |
|---|---|---|---|
| hot spill 전체 지연이 재적재를 줄인다 (H533, 5 over-3) | `loop-defer-all-hot-spills` | 20261213-051025-h533-865f6d25c7: ud 12.336, miniz 5.220 등 baseline과 완전 동일 | 기각 (H533 preset에 loop-residency가 없어 무효) |
| 위 + residency 활성 | `loop-residency` + `loop-defer-all-hot-spills` | 20261213-051118-h533-9c569c608f: ud 12.34->15.31, miniz 5.22->7.73, geo +6.65 | 기각 (악화) |
| fetch 가중치를 낮추면 C6 RVC 회귀가 준다 | 신규 `flow-ra-riscv-fetch-weight` (mode18) | 20261213-050321-c6-2b7d10e2dd: 정적 개선에도 실측 bs 4.41->16.16, sglib 5.24, geo +3.81 | 기각 (코드 되돌림, 드라이버 661bfab37494 복귀) |

## 2026-12-13 BEEBS ud 실측과 원인 정정

입력은 `n = 5`다. 첫 번째 삼각 루프의 내적 길이는 0~4, 두 번째는 1~5다.
따라서 4개씩 처리하는 본체에 들어가는 경우는 각각 15회 중 1회와 3회뿐이다.
깊이 3의 명령 수만으로 전체 비용을 추정하면 짧은 경로에서 반복되는 주소 계산과
스택 접근을 놓친다. 앞 절의 LDRD 인접 레지스터 가설은 이번 최적화에 사용하지 않았다.

| 보드 | Greedy | 기존 Flow | 변경 Flow | Greedy 대비 | 변경 후 실행 |
|---|---:|---:|---:|---:|---|
| H533 | 196,215 | 220,421 | 192,757 | −1.762% | 20261213-053154-h533-cc0f10c763 |
| C6 | 196,477 | 196,987 | 194,642 | −0.934% | 20261213-053154-c6-6268dca49d |

단위는 cycles/window다. 기존 기본값 실행은 `20261213-051631-h533-7cbf755eaf`와
`20261213-051631-c6-2b2dfd37a4`다. 새 드라이버는 `0a8a7c3dbe05`다.

- H533은 반복 변수로 재계산 가능한 주소와 오프셋을 찾아 래치 갱신을 줄인다.
  분기 뒤의 연속된 로드는 기준 주소를 공유한다. 루프에서 5개 이상의 명령이 읽는
  단일 정의 값이 자식 루프를 통과만 하면 진입과 이탈 지점에서 구간을 나눈다.
  구간 분할만 적용하면 +5.983%(`20261213-052859-h533-b5566c5eff`),
  분할을 빼면 +7.513%(`20261213-052747-h533-d4102689d4`)였다.
- C6은 호출이 없는 깊이 3 이상 중첩 루프 함수에서 압축 명령 길이 기준으로 배치한다.
  나머지 함수에는 기존 fetch 정책을 유지한다.

재현 명령은 각 줄을 따로 실행한다.

```
/Users/dayo/RA/tools/ra-agent eval h533 ud
/Users/dayo/RA/tools/ra-agent eval h533 ud --flow-opt=-flow-ra-thumb-gap-reads=0
/Users/dayo/RA/tools/ra-agent eval c6 ud
/Users/dayo/RA/tools/ra-agent eval c6 ud --flow-opt=-flow-ra-riscv-compact-depth=0
```

## H533 TACLeBench 기본 평가 범위

기본 `-O3` 전체 평가에서 H533만 `tacle/mpeg2`를 제외한다. H533은 BEEBS 80개,
TACLeBench 49개, Embench 19개로 총 148개다. C6을 비롯한 다른 아키텍처에는
이 제외 조건을 적용하지 않는다. H533의 TACLeBench 기본 실행은 다음과 같다.

```
/Users/dayo/RA/tools/ra-agent eval h533 --suite tacle binarysearch bitcount bitonic bsort complex_updates countnegative crc fac fft filterbank fir2dim iir insertsort jfdctint lms ludcmp matrix1 md5 minver pm prime quicksort recursion sha st adpcm_dec adpcm_enc ammunition anagram audiobeam cjpeg_transupp cjpeg_wrbmp dijkstra epic fmref g723_enc gsm_dec gsm_encode h264_dec huff_dec huff_enc ndes petrinet rijndael_dec rijndael_enc statemate susan lift powerwindow
```

### H533 mpeg2 링크 오류와 별도 진단

기본 실행 `20261213-054659-h533-20d306eeca`에서 Greedy 링크 단계의 `.bss`가
SRAM을 11,080바이트 초과했다. 단독 빌드 `20261213-055810-h533-7c4414eb21`에서도
재현됐다. H533 SRAM 272 KiB에서 입력 배열 `mpeg2_oldorgframe` 90,112바이트와
측정 간 복원용 사본이 합계 176 KiB를 사용한다. 링커는 스택 32 KiB도 확보한다.
남은 64 KiB에 코드, 나머지 데이터, `mpeg2_mbinfo[352]`를 포함한 BSS가
들어가야 한다. Greedy 링크가 Flow 컴파일보다 먼저 실행되므로 Flow 배정
옵션만으로 이 오류를 해결할 수 없다.

기본 실행과 분리해서 양쪽에 같은 옵션으로 루프 펼치기만 끄면 측정할 수 있다.

```
/Users/dayo/RA/tools/ra-agent eval h533 --suite tacle mpeg2 --clang-opt=-fno-unroll-loops
```

`20261213-060107-h533-299cc4e9a0`에서 Greedy 178,978,578, Flow 186,949,422
cycles/window(+4.454%)를 기록했다. 이 결과는 기본 옵션으로 측정된 49개 TACLeBench
케이스의 평균과 별도로 보고한다.

## 2026-12-13 C6 회귀 제한

드라이버 `718fc54128d4`에서 기본 `-O3` 조건으로 149개를 측정했다.
`beebs/ud` 개선 이후의 기본값(`0a8a7c3dbe05`)과 비교해 Greedy 대비
+3% 초과는 13개에서 0개, 최대 회귀는 +9.388%에서 +2.966%,
케이스별 비율의 기하평균은 −0.286%에서 −1.506%로 개선됐다.
하드웨어 실측에 근거한 수치라 임의의 입력에서 +3%를 보장하지는 않는다.

- 압축 명령 길이가 2바이트 달라지면 뒤따르는 분기 목적지의 4바이트
  인출 경계도 바뀐다. `-flow-ra-riscv-align-hot-targets`는 함수 진입 이상으로
  자주 실행되는 루프 블록 중 실제 분기 경로가 들어오는 곳을 선별한다.
  레지스터 재배치 비용을 계산하기 전에 그 블록의 정렬을 4바이트로 올린다.
  재귀·간접 호출, 분기 밀도, 루프 깊이, 메모리 접근과 연산 구성을 보고
  패딩 비용이 클 수 있는 함수는 기존 배치를 유지한다.
- `-flow-ra-spill-reload-lead=1`은 스택에서 다시 읽은 값을 바로 사용하는 경우
  간섭과 메모리 의존성이 허용하는 범위에서 한 명령 일찍 재적재한다.
  H533의 기존 재적재 거리 3은 유지한다.

최종 빌드에서 옵션 한 개만 끈 대조군과 비교했다.

| 케이스 | 끈 옵션 | 대조군 | 최종 | 대조군 실행 |
|---|---|---:|---:|---|
| beebs/stringsearch1 | align-hot-targets | +9.388% | +2.959% | 20261213-080041-c6-29c6708b65 |
| tacle/adpcm_enc | align-hot-targets | +5.167% | −0.077% | 20261213-080109-c6-4cf7a0bd8f |
| embench/xgboost | align-hot-targets | +4.664% | +1.527% | 20261213-080121-c6-3e6c97a32f |
| embench/nettle-sha256 | spill-reload-lead | +3.857% | +2.077% | 20261213-080136-c6-79eedb3f48 |
| beebs/ud | riscv-compact-depth | +0.260% | −0.934% | 20261213-080145-c6-1cafec477f |

재측정한 `beebs/stringsearch1`, `beebs/ud`, `tacle/bitonic`, `tacle/jfdctint`는
모두 본 실행과 같은 사이클을 기록했다. 기본 재측정 실행은
`20261213-075926-c6-bd658c4b8d`, `20261213-075939-c6-29d4ccf286`이고,
`--refresh-greedy` 재측정 실행은 `20261213-075951-c6-08c17cb7cb`,
`20261213-080013-c6-16094dd538`이다.

서버 재시작으로 `20261213-070642-c6-92885518ac`와
`20261213-071039-h533-f2b79f4526`가 `BrokenPipeError [Errno 32]`로 중단됐다.
전체 집계에는 두 실행 모두 제외하고 최종 드라이버로 재측정한 결과만 사용했다.

## 2026-12-13 H533 회귀 제한

드라이버 `2d71bee68e11`의 H533 기본값에 `-flow-ra-thumb-pressure-order`를
추가했다. 입력 이름이나 함수 이름을 사용하지 않고, Cortex-M33의 기계어 함수마다
첫 라이브 구간을 큐에 넣기 전에 할당 순서를 고른다. 재적재 거리 3과 기존
`thumb-gap-reads=5`는 유지했다.

- 호출이 있고 블록 64개 이상, 가상 레지스터 512개 이상인 함수에서 루프 블록이
  16명령 이상이면 spill 가중치를 우선한다. 블록별로 짧은 구간이 많아도 호출과
  분기를 가로질러 쓰는 값의 재적재 비용이 클 수 있다.
- 루프가 중첩되지 않고 루프 블록이 64명령 이상인 경우 연산 구성을 확인한다.
  곱셈이나 캐리 연산이 있으면 spill 가중치를 우선하며, 포화 연산이 함께 있으면
  기존 순서를 유지한다. 가중치를 쓰는 경로는 `localOrder`를 끄므로 물리 레지스터
  선택에도 기존 `cheapestFree` 경로를 사용한다.
- 위의 긴 루프에서 곱셈과 캐리 연산이 없고 바이트와 워드 로드가 함께 있으면
  지역 구간은 정의 순서를 유지하고 전역 구간은 길이를 우선한다.

이 기준은 실측으로 정한 휴리스틱이다. 모든 함수에서 지역 순서를 끈 실험
`20261213-081111-h533-f4cb703a5b`은 재적재 거리도 5로 바꿨으며,
`slre`가 +6.526%, `ud`가 +0.835%로 악화됐다. 첫 선택 규칙을 적용한
`20261213-083528-h533-506c7864ef`에서는 `tacle/gsm_dec`가 +6.327%였다.
포화 연산을 구분한 최종 실행에서 +0.083%로 복구했다.

최종 빌드에서 새 옵션만 끈 대조군은 `20261213-091910-h533-e07e568613`이다.
아래는 BEEBS 실측이며 사이클 단위는 cycles/window다.

| 케이스 | Greedy | 옵션 끔 | 옵션 켬 | Greedy 대비 변화율(끔) | Greedy 대비 변화율(켬) |
|---|---:|---:|---:|---:|---:|
| miniz | 838,813 | 882,597 | 857,926 | +5.220% | +2.279% |
| aha-mont64 | 195,559 | 203,799 | 193,679 | +4.214% | −0.961% |
| fdct | 4,034,579 | 4,198,419 | 3,956,755 | +4.061% | −1.929% |
| ndes | 186,138 | 191,899 | 186,249 | +3.095% | +0.060% |
| ud | 196,215 | 192,757 | 192,757 | −1.762% | −1.762% |

기본 `-O3`에서 H533 148개 중 +3% 초과는 4개에서 0개로 줄었다. 최대 회귀는
Embench `aha-mont64`의 +2.825%이고 기하평균은 −0.881%에서 −1.035%로
개선됐다. ±1%를 무승부로 보면 38승 89무 21패다. C6의 149개도 모두 재측정했고,
각 케이스의 사이클이 이전 드라이버 `718fc54128d4`와 같았다.
보드별 결과와 실행 ID는 [전체 측정 결과](BENCHMARKS.md)에 있다.

최종 드라이버에서 `--refresh-greedy`로 H533 10개와 C6 6개를 재측정했다.
두 할당기 모두 16개 케이스의 사이클이 본 실행과 일치했다. H533은
`20261213-091958-h533-d1a98b280e`, `20261213-092246-h533-8c30993e33`,
`20261213-092357-h533-d45a13bca4`이며 C6은 `20261213-092619-c6-9824bf5f97`,
`20261213-092641-c6-cc4b4d23d7`, `20261213-092857-c6-09e24d83aa`이다.
