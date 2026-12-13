# LLVM 레지스터 할당기 실험

## 작업 디렉터리

회귀 분석 에이전트는 `~/RA/driver/`에서 시작하고 그 디렉터리 안의 파일만 수정한다. 할당기·비용 모델·네트워크·LLVM 옵션은 `native/`, 보드 평가 기본 옵션은 `presets.json`에 있다. `~/RA/llvm-driver/`는 LLVM 19 시절 구현이다.

평가 인프라 변경은 사용자가 해당 변경을 요청한 작업에서만 한다. 일반 최적화 작업에서는 `tools/`, `research/`, `frozen/`, `gemini/`, `results/`, 보드 설정과 benchmark 소스는 읽기 전용이다. 기존 결과, 실패 기록, 캐시 포인터를 사람이 편집하지 않는다.

## 필수 평가 절차

- 회귀 분석 세션은 `workspace-write`와 `approval_policy=never`로 실행한다. 권한 상승 요청 및 승인 규칙 변경을 금지한다. 평가에는 사전에 허용된 helper를 기본 권한으로 호출한다.
- 모든 빌드·계측·결과 확인은 루트의 `ra`로 실행한다. Codex는 빌드·평가 시 전용 권한으로 이 helper를 호출하는 `/Users/dayo/RA/tools/ra-agent`를 절대 경로로 사용한다.
- 실행 도구의 `workdir`는 `/Users/dayo/RA/driver`로 지정한다. `ra-agent` 호출은 단독 명령으로 제출하고, 출력은 도구의 `max_output_tokens`로 제한한다.
- `../ra list --suite beebs`로 입력을 찾고 `/Users/dayo/RA/tools/ra-agent build h533 bs`로 컴파일을 확인한다. 실측은 같은 실행기의 `eval h533 bs` 또는 `eval c6 bs`로 한다.
- Flow 실험 옵션은 예를 들어 `--flow-opt=-flow-ra-price-call-survival=8`로 넘긴다. boolean 옵션은 `--flow-opt=-flow-ra-commit-gaps=false`처럼 끄거나 `=true`로 켠다. 양쪽에 공통인 옵션에는 `--clang-opt=-O2`, `--llc-opt=-align-all-functions=4`를 쓴다. 여러 옵션은 각각 반복한다.
- 결과는 `../ra report RUN_ID`, 아키텍처별 현황은 `../ra summary`로 확인한다. 코드 변경을 평가할 때는 같은 suite·case·컴파일 옵션을 사용하고, 출력된 run ID를 남긴다.
- OpenOCD·USB·시리얼 직접 접근, 원본에 타이머 삽입, 임의 결과 파서, 과거 연구 스크립트로의 우회 실행은 금지한다. 보드 점유 시 종료 코드 75를 그대로 보고한다. 프로세스 종료나 잠금 파일 삭제로 점유를 풀지 않는다.
- H533과 ESP32-C6를 먼저 평가한다. AVR·ARM64·AMD64는 기존 결과를 조회한다. 최적화 지표는 Greedy 대비 cycle 변화율이다. 호스트 시간 측정치는 단위 ns를 유지한다.

평가·집계 명령은 하네스, benchmark 입력, OpenOCD 실행 코드, 판정 코드의 지문을 검사한다. 지문 불일치는 평가 인프라 오류로 보고한다. 드라이버 변경을 통과시키기 위해 `tools/protocol.json`을 갱신하지 않는다.
