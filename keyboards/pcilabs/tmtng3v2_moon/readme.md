# TMTNG 3v2 Moon с GD32F303CCT6

| Физическая клавиша | Датчик Холла |
| --- | --- |
| Левая, по умолчанию Z | PA3, вывод 13 LQFP48 |
| Средняя, по умолчанию X | PA2, вывод 12 LQFP48 |
| Правая, по умолчанию C | PA1, вывод 11 LQFP48 |

После установки DapBoot цели `TMTNG3V2_GD32` отключите кабель, полностью зажмите левую `Z` и снова подключите USB. `X` и `C` держите отпущенными. DapBoot проверяет `Z` при включении питания до запуска QMK. Назначение клавиш в QMK на эту проверку не влияет. Отпустите `Z` после обнаружения DFU.

## Ручное обновление DapBoot через USB

Нужны `dfu-util`, QMK MSYS или аналогичная среда сборки, Python с HIDAPI. Ниже команды для QMK MSYS. Запускайте их в корне репозитория QMK. При наличии готового `pcilabs_tmtng3v2_moon_default_dapboot_update.bin` сборку можно пропустить.

```sh
make -C /c/Users/timass/dapboot/src TARGET=TMTNG3V2_GD32 clean
make -C /c/Users/timass/dapboot/src TARGET=TMTNG3V2_GD32
make pcilabs/tmtng3v2_moon:default DAPBOOT_UPDATE_BIN=/c/Users/timass/dapboot/src/dapboot-tmtng3v2-rewritten.bin
```

1. Войдите в текущий DFU, например командой перехода в загрузчик в конфигураторе. Выполните `dfu-util -l` и скопируйте серийный номер нужного DapBoot в переменную `DFU_SERIAL`. Это серийный номер DFU, а не серийный номер QMK.
2. Скачайте копию приложения. Ограничьте файл восстановления диапазоном приложения `0x08002000–0x0801EFFF`. Старый DapBoot ревизии `0111` может включать в скачанный файл ещё две страницы настроек.

```sh
DFU_SERIAL='серийный_номер_из_dfu-util'
dfu-util -d 1209:db42 -S "$DFU_SERIAL" -a 0 -U backup-dfu.bin
python3 -c 'from pathlib import Path; b=Path("backup-dfu.bin").read_bytes(); assert len(b)>=0x1d000, "Incomplete DFU upload"; Path("backup-qmk.bin").write_bytes(b[:0x1d000])'
```

3. Установите **сервисную QMK** через текущий DapBoot. Перед этим убедитесь, что `backup-qmk.bin` создан. Обычная команда DFU записывает файл по `0x08002000`, поэтому непосредственно файл `dapboot-tmtng3v2-rewritten.bin` ей передавать нельзя.

```sh
dfu-util -d 1209:db42 -S "$DFU_SERIAL" -a 0 -D pcilabs_tmtng3v2_moon_default_dapboot_update.bin
```

4. Когда 3v2 запустится в режиме клавиатуры, проверьте номер нужного устройства в выводе `--list`. Проверьте статус и запустите установку с этим номером вместо `1`. Для подтверждения введите `Tmtng Rewritten`. Не отключайте USB во время записи.

```sh
TOOL=keyboards/pcilabs/pcilabs_common/dapboot/util/dapboot_update.py
python3 "$TOOL" --list
python3 "$TOOL" --device 1
python3 "$TOOL" --device 1 --install
```

5. Дождитесь `installed and verified`. Команда `dfu-util -l` должна показать ревизию `0113`. Затем верните обычную прошивку клавиатуры из копии.

```sh
dfu-util -l
dfu-util -d 1209:db42 -S "$DFU_SERIAL" -a 0 -D backup-qmk.bin
```

6. После запуска обычной QMK проверьте вход с зажатой левой `Z` при подключении USB. В Диспетчере устройств Windows может сохраниться старое имя. Для проверки новой версии используйте `ver=0113` в выводе `dfu-util -l`.

`dfu-util` может вывести `LIBUSB_ERROR_IO` сразу после `Download done` при автоматической перезагрузке. В этом случае убедитесь, что устройство появилось в ожидаемом режиме, прежде чем продолжать.

Если питание прервётся при записи первых 8 КиБ, USB DFU может перестать работать. Для восстановления нужен доступ к заводскому режиму `BOOT0=1`, `BOOT1=0` и USART0 (`PA9`/`PA10`) через UART 3,3 В.
