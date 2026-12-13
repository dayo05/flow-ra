# 할당기 회귀 분석

이 디렉터리가 에이전트의 편집 범위다. `native/FlowRA.cpp`와 인접 헤더에서 할당기·비용 네트워크를, `presets.json`에서 H533·C6 평가 기본 옵션을 변경한다. 네이티브 컴파일 드라이버 소스는 `native/tools/`에 있다.

권한 상승 요청은 금지한다. 명령은 기본 권한으로 호출하고, `require_escalated` 또는 추가 권한 요청을 사용하지 않는다. 권한 때문에 실패하면 기존 `ra-agent`로 복구한다. 특정 케이스·보드가 계속 막히면 명령과 오류를 기록하고 가능한 다음 케이스·보드·분석으로 진행한다. 누락된 측정은 최종 보고에 표시한다. 사용자 목표를 달성했거나 허용된 작업이 모두 막혔을 때 결과를 보고한다. 승인 정책이나 허용 규칙을 실험 중에 바꾸지 않는다.

Codex에서 빌드와 평가는 `/Users/dayo/RA/tools/ra-agent`의 절대 경로로 실행한다. 예를 들어 `/Users/dayo/RA/tools/ra-agent eval h533 bs`, `/Users/dayo/RA/tools/ra-agent eval c6 --suite embench crc32`를 사용한다. 네이티브 드라이버와 플러그인 빌드는 `/Users/dayo/RA/tools/ra-agent driver-build`로 실행한다. 이 명령들은 프로젝트 실행 규칙을 통해 루트의 `ra` helper로 전달된다.

보드 없이 벤치마크를 비교할 때도 같은 실행기의 `build c6 …` 또는 `build h533 …`를 쓴다. 한 실행의 옵션은 `--flow-opt`로 바꾼다. 예를 들어 `--flow-opt=-flow-ra-commit-gaps=false`로 끄고 `--flow-opt=-flow-ra-commit-gaps=true`로 켠다. 여러 옵션은 각각 전달한다. 보드 기본값을 바꿀 때는 `presets.json`을 수정한다. `build`와 `eval`은 같은 규칙을 사용하며, `run.json`의 `flow_options`에 요청한 변경분을, `allocator_options`에 최종 Flow 할당 정책을 기록한다.

실행 도구의 `workdir`를 `/Users/dayo/RA/driver`로 지정하고, `cmd`에는 위 절대 경로와 helper 인자만 넣는다. 클라이언트가 앞에 `cd /Users/dayo/RA/driver &&`를 붙이는 경우 디렉터리 이동과 helper 명령은 각각 승인 규칙을 적용받는다. 출력 길이는 실행 도구의 `max_output_tokens`로 조절한다. `2>&1 | tail`을 붙이면 셸 전체가 승인 대상이 될 수 있고 helper의 종료 코드가 가려진다.

조회는 `../ra list`, `../ra report RUN_ID`, `../ra summary`를 사용한다. 상위 `AGENTS.md`의 보드·측정 규칙을 따르고, 계측 또는 결과 집계 문제가 발견되면 실패한 run ID와 오류를 보고한다.

## 실행 규칙 (필수) — 압축 후에도 반드시 유지

> 요약/압축 이후에도 유효: 파이프 기호와 &&, ;, 달러괄호, 백틱 금지. 한 번에 helper 명령 하나. 빌드·평가는 /Users/dayo/RA/tools/ra-agent 절대 경로만.


- **`|` 파이프를 절대 쓰지 않는다.** `2>&1 | tail`, `cmd | head`, `xargs` 파이프 등 어떤 형태도 금지. 파이프는 이 환경의 sandbox(`sandbox-exec: sandbox_apply`)를 즉시 깨뜨린다.
- **`&&`, `;`, `$(...)`, 백틱으로 명령을 연결하지 않는다.** `exec_command` 한 번에 명령 하나만 넣는다.
- 출력은 `max_output_tokens`로만 줄인다. 필터링이 필요하면 파이프 대신 `python3` 스크립트 안에서 처리한다(프로세스 치환 `< <(...)`는 허용).
- 이 규칙은 context 압축/요약과 무관하게 항상 유효하다. 요약본에 이 항목이 없으면 이 파일을 다시 읽는다.
