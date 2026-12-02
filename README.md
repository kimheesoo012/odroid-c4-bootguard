# odroid-c4-bootguard

Odroid-C4 U-Boot(odroidg12-v2015.01)에 추가한 **부팅 환경 진단 + 무결성 검사 + 인증 게이트** 커스텀 명령어입니다.
임베디드시스템설계및실습 기말대체 팀 프로젝트 (한국해양대학교 인공지능공학부).

## 개요

리눅스가 시작되기 전, U-Boot 단계에서 부팅 설정을 검사합니다.

- 모두 정상이면 그대로 부팅
- 이상이 있으면 어떤 값이 문제인지 출력하고, 관리자 패스워드를 입력해야만 부팅

## 파일

| 파일 | 내용 |
|---|---|
| `bootdiag.c` | 1~3단계: 설정 진단 + CRC 무결성 + 인증 게이트 |
| `bootdiag_step4.c` | 1~4단계: 위 내용 + 검증 데이터 보호 메모리 영역 (`bootdiag seal` / `verify`) |

## 검사 항목

| 항목 | 검사 내용 |
|---|---|
| bootcmd | 값이 설정되어 있는지 |
| bootargs | `root=` 가 있는지 (환경변수가 없으면 boot.ini 에서 확인) |
| Kernel Image | 파일 존재 + CRC32 무결성 |
| Device Tree | 파일 존재 + CRC32 무결성 |

## 명령어

| 명령어 | 설명 |
|---|---|
| `bootdiag` | 부팅 설정 진단 |
| `bootdiag save` | 현재 kernel/dtb CRC32 를 기준값으로 등록 |
| `bootdiag setpw <pw>` | 관리자 패스워드 설정 (CRC32 값만 저장) |
| `bootguard` | 진단 후 PASS 면 부팅, FAIL 이면 패스워드 요구 (3회 실패 시 리셋, ESC 는 프롬프트) |

## 출력 예시

```
========== BOOT DIAGNOSTIC ==========

[PASS] bootcmd      : Valid
[PASS] bootargs     : Valid (boot.ini)
[PASS] Kernel Image : Found, CRC OK
[PASS] Device Tree  : Found, CRC OK

[RESULT] Boot configuration is valid.
=====================================
```

```
========== BOOT DIAGNOSTIC ==========

[PASS] bootcmd      : Valid
[FAIL] bootargs     : Invalid root device
[FAIL] Kernel Image : Modified (CRC 3a1f09c2 != 12345678)
[PASS] Device Tree  : Found, CRC OK

[RESULT] 2 errors detected.
=====================================
```

## 적용 방법

1. `bootdiag.c` 내용을 U-Boot 소스의 `common/cmd_misc.c` 맨 아래에 추가
2. 빌드

   ```
   export CROSS_COMPILE=aarch64-none-elf-
   make odroidc4_defconfig
   make -j$(nproc)
   aarch64-none-elf-nm build/u-boot | grep bootdiag
   ```

3. `sd_fuse/u-boot.bin` 을 보드로 옮겨 퓨징

   ```
   sudo ./sd_fusing.sh /dev/mmcblk1 && sync
   ```

4. U-Boot 프롬프트에서 설정

   ```
   bootdiag save
   bootdiag setpw <password>
   setenv bootcmd_orig 'run boot_default'
   setenv bootcmd 'bootguard'
   saveenv
   ```

## 환경변수

| 변수 | 기본값 | 설명 |
|---|---|---|
| `diag_part` | `1:1` | mmc 1번(SD) 1번 FAT 파티션 |
| `diag_kernel` | `image.gz` | 커널 파일 이름 |
| `diag_fdt` | `meson64_odroidc4.dtb` | Device Tree 파일 이름 |
| `diag_kcrc` / `diag_fcrc` | - | kernel / dtb CRC32 기준값 |
| `diag_pwcrc` | - | 패스워드 CRC32 (없으면 기본 패스워드) |
| `bootcmd_orig` | - | 원래 부팅 명령 |

## 시연 (FAIL 만들기, saveenv 하지 않음)

```
setenv bootargs console=ttyS0     # bootargs FAIL
setenv diag_kcrc 12345678         # Kernel Modified
bootguard                         # 패스워드 입력 요구
```

## 복구

```
setenv bootcmd 'run boot_default'
saveenv
```

SD 카드를 PC 에서 다시 구우면 원상 복구됩니다.

## 진행 상황

- [x] 1단계: bootcmd / bootargs / kernel / dtb 진단 (보드 동작 확인)
- [ ] 2단계: CRC32 무결성 검사
- [ ] 3단계: 인증 게이트(bootguard)
- [ ] 4단계: 검증 데이터 보호 메모리 영역 (bootdiag_step4.c)
- [ ] 발표·시연
