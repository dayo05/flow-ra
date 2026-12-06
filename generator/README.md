# 랜덤 2,000개 코퍼스

보고서 5절의 호스트 랜덤 행과 §8 재현 절차가 쓰는 AMD64 코퍼스입니다.

## 두 가지 코퍼스

| 파일 | 용도 | 2,000개의 정체 |
| --- | --- | --- |
| `flow-direct/verification/amd64-cases.json.gz` | 호스트 시간/크기 비교 | `void fNNNN(U *s)` 직선형 함수 2,000개 |
| `random-2000-five-targets/cases.c` | UnoㆍH533ㆍC6 보드 실행 | `U sample_N(const U *p, U n)` 함수 2,000개 |

둘은 서로 다른 모집단입니다. 이름이 같아 보이는 `f0000`이 두 번 나오는 것은
`training` 1,000개와 `holdout` 1,000개가 같은 이름 공간을 쓰기 때문이고,
소스는 2,000개 모두 다릅니다.

## 호스트 코퍼스 구성

- 함수 2,000개 = `training` 1,000 + `holdout` 1,000
- 함수 하나는 `void fNNNN(U *s)` 하나, 96워드 상태 배열, `main` 없음
- 읽기 창 `s[0]`–`s[31]`, 쓰기 창 `s[48]`–`s[87]`
- 분기ㆍ루프 조건 `s[88]`–`s[91]`, 데이터 의존 인덱스 `s[92]`
- 틀 9종이 10자리를 돌며 `if/else` 틀만 두 번 → 모양별 200개 또는 400개
- 읽기 0–32개, 쓰기 0–32개 저장

## 보드 코퍼스

`board-corpus/`에 보드 실행용 2,000개 코퍼스를 그대로 넣었습니다.

| 파일 | 내용 |
| --- | --- |
| `board-corpus/cases.c.gz` | `U sample_N(const U *p, U n)` 함수 2,000개, 31,525줄 |
| `board-corpus/design.json` | `functions=2000`, 시드 `2987936247`, `inputs_per_function=64` |
| `board-corpus/support.c` | `adjust()` 1개 |

```sh
gunzip -c board-corpus/cases.c.gz > /tmp/cases.c   # 원본과 바이트 동일
```

이 코퍼스는 위 호스트 코퍼스와 모집단이 다릅니다. 호스트 쪽은 `void fNNNN(U *s)`
직선형 함수이고, 이쪽은 `p`ㆍ`n`을 받아 벡터ㆍ루프ㆍ분기를 섞은 함수입니다.
생성기의 고정 시드는 이 `design.json`에서 빌려온 값입니다.

## 시드에 대한 주의

스크립트의 고정 시드 `2987936247`은 호스트 코퍼스의 원 시드가 아니라
보드 실행용 코퍼스(`random-2000-five-targets/design.json`)에서 빌려온 값입니다.
같은 파일의 `inputs_per_function=64`, `initial_input_state=295204145`도 보드
코퍼스 값이며 호스트 코퍼스와는 무관합니다. 원 난수열 복원이 목적이 아니므로
시드 값 자체는 설계 재현에 영향을 주지 않고, 어떤 시드를 줘도 틀·창·분할
구성은 동일합니다.

## 재현

```sh
# 1) 동결 코퍼스를 그대로 다시 컴파일·해시 대조 (권장)
python3 flow-direct/verify.py flow-direct
python3 flow-direct/verify.py flow-direct --quick   # 커널 5 + 함수 3

# 2) 동결 코퍼스 구성 세기
python3 generator/gen_amd64_corpus.py --stats flow-direct/verification/amd64-cases.json.gz

# 3) 같은 설계로 새 코퍼스 만들기 (시드 2987936247)
python3 generator/gen_amd64_corpus.py --out corpus.json.gz
python3 generator/gen_amd64_corpus.py --emit-c corpus.c   # 한 파일 C, 심볼은 split_ 접두어
```

## 재현 범위

바이트 단위 재현이 필요하면 `amd64-cases.json.gz`를 그대로 쓰십시오. 각 항목에
C 소스와 기대 객체 해시가 함께 들어 있습니다. 이 스크립트가 만드는 코퍼스는 같은
설계(함수 수, 분할, 틀 분포, 창, `main` 없음)를 따르는 새 표본입니다.
