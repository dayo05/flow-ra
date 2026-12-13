# Embench 벤치마크 등록 매뉴얼

새 C 커널은 등록 담당자가 `~/RA`에서 한 번 추가한다. 아래 예시의 케이스 이름은 `dotprod`다. 등록 후 회귀 분석 에이전트는 `~/RA/driver`에서 같은 이름으로 평가를 반복한다.

## 1. 커널과 정답 검사 작성

```sh
cd ~/RA
mkdir research/work/ra-publication/embench-iot/src/dotprod
```

새 폴더에 `dotprod.c`를 넣는다. 폴더 이름이 CLI의 케이스 이름이 되고, 폴더 바로 아래의 모든 `.c` 파일이 함께 컴파일된다. 커널 진입점이 있는 파일에서 `#include "support.h"`를 사용하고 다음 네 함수를 구현한다. 기존 구현은 [crc32 소스](../research/work/ra-publication/embench-iot/src/crc32/crc_32.c)에서 볼 수 있다.

| 함수 | 구현할 내용 |
| --- | --- |
| `void initialise_benchmark(void)` | 매 샘플을 같은 입력과 초기 상태에서 시작하게 한다. |
| `void warm_caches(int heat)` | 커널에 필요한 워밍업을 수행한다. |
| `int benchmark(void)` | 측정할 연산을 수행하고 결과 또는 체크섬을 반환한다. |
| `int verify_benchmark(int result)` | 반환값이 독립적으로 구한 기대값과 일치하면 `1`, 다르면 `0`을 반환한다. |

예를 들어 내적 커널은 입력 벡터를 초기화하고, `benchmark()`에서 내적을 계산해 반환한다. 공통 하네스가 워밍업을 마친 뒤 `benchmark()` 호출 직전과 직후에 cycle을 읽고, 측정이 끝나면 반환값을 검증한다. 타이머와 OpenOCD 처리는 helper가 담당한다.

## 2. 추가한 소스의 지문 등록

프로젝트 루트에서 아래 명령을 실행한다. 목록에 `dotprod`가 보이면 케이스가 발견된 것이다. Git 출력에서 이번에 등록할 파일을 확인한다.

```sh
./ra list --suite embench
git -C research/work/ra-publication/embench-iot status --short --untracked-files=all -- src
git -C research/work/ra-publication/embench-iot diff HEAD -- src
```

다음 명령은 Embench `src/` 전체의 지문을 출력한다. 의도한 소스 변경을 확인한 뒤 [tools/protocol.json](../tools/protocol.json)의 `research/work/ra-publication/embench-iot/src` 항목 값만 이 출력값으로 교체한다.

```sh
python3 -B -c 'import sys; sys.path.insert(0, "tools"); import protocol; print(protocol.fingerprints()["research/work/ra-publication/embench-iot/src"])'
```

## 3. H533과 C6에서 등록 확인

```sh
./ra eval h533 --suite embench dotprod
./ra eval c6 --suite embench dotprod
```

평가 중에는 별도 터미널에서 두 보드의 케이스와 진행률을 함께 볼 수 있다. 한 보드만 보려면 그 이름만 남긴다.

```sh
cd ~/RA
./ra summary --board h533 c6 --watch
```

`eval`은 소스 지문 확인, Greedy·Flow 빌드, 실기 측정, 정답과 상태 검증까지 수행한다. 보드 없이 빌드만 확인하려면 같은 인자로 `./ra build`를 사용한다. `measurement protocol changed`가 나오면 오류에 표시된 경로를 확인한다. 보드 점유로 종료 코드 `75`가 나오면 보드가 비었을 때 재시도한다.

각 `eval`이 출력한 실행 ID를 아래 `RUN_ID` 자리에 넣어 결과를 확인한다. 첫 실측에서 Greedy 기준값이 생기고, 이후 같은 측정 조건에서는 helper가 검증된 기준값을 재사용한다.

```sh
./ra report RUN_ID
./ra summary
```

## 회귀 분석 에이전트에 넘길 명령

등록을 마치면 에이전트에 suite, 케이스 이름, 비교 기준이 될 두 보드의 실행 ID를 전달한다. 에이전트는 `driver/`에서 할당기를 변경하고 아래 명령으로 다시 측정한다. 소스 지문 등록은 벤치마크 등록 담당자의 작업이다.

```sh
cd ~/RA/driver
/Users/dayo/RA/tools/ra-agent eval h533 --suite embench dotprod
/Users/dayo/RA/tools/ra-agent eval c6 --suite embench dotprod
```

## 주소와 무관한 결과 검사

새 케이스에는 계산 결과를 독립적으로 확인하는 `verify_benchmark`를 제공한다. 참조 벡터가 없는 포트는 `ra_benchmark_output(void)`에서 출력 배열이나 픽셀의 초기화된 값만 순서대로 해시해 Greedy와 비교할 수 있다. `adapter/ra_output.h`의 `ra_output_bytes`를 사용한다. 포인터가 가리키는 버퍼는 유효한 동안 내용과 길이를 사용한다. 함수 주소, 포인터 표현, 레지스터 번호, 스택 주소, 구조체 패딩을 입력으로 넣으면 할당기가 바뀔 때 오탐이 생긴다.
