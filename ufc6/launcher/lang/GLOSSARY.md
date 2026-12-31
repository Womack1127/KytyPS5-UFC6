<!-- KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6 -->
<!-- Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay. -->

# Words that must be the same everywhere

Two rules decide:

1. **The name of a setting is translated**, because players could not read it otherwise. Once it is chosen, every other text
   uses exactly the same words for it (`lang.py <file>` lists where not). In Russian, Turkish and Korean, put the name in
   quotation marks in its basic form instead of bending it: выключите «Генерация кадров».
2. **Names of products, files and things players search for on the internet stay English.** Reports and logs are English,
   too, so whoever helps a player sees the English name there.

## Stays English

| Term | Why |
| :--- | :--- |
| PS5 Pro, PS5, UFC 6 | names |
| DLSS, DLAA, FSR, Reflex, Streamline, MFG Unlocker, Anti-Lag | names of NVIDIA, AMD and others; the drivers call them so in every language |
| Mailbox, Fifo, Immediate | Vulkan's names of the present modes; guides use them |
| VSync, HDR10, FXAA, FPS, GPU, CPU, RAM, RTX | the same in games of every language |
| Parsectagon, GitHub, Discord, Dynasty Team | names |
| DualSense, Xbox, L1, R2, LT, RB, Options | printed on the controller |
| Enter, Shift, Ctrl, Alt, Tab, F10 | printed on the keyboard |
| eboot.bin, sce_sys, nvngx_dlss.dll, dlss folder, `_Logs`, `--gpu`, KYTY_... | files, folders, switches: a player has to find or type them |
| launcher | the program is called that; Korean writes 런처, Russian лаунчер |

## Translated, always the same way

The columns are proposals; the translator of a language may choose a better word, once, and then everywhere.

| Term | Português (Brasil) | Español | Русский | 한국어 | Türkçe |
| :--- | :--- | :--- | :--- | :--- | :--- |
| PS5 Pro mode | modo PS5 Pro | modo PS5 Pro | режим PS5 Pro | PS5 Pro 모드 | PS5 Pro modu |
| Upscaling | upscaling | reescalado | масштабирование | 업스케일링 | ölçek yükseltme |
| Upscaler quality | Qualidade do upscaler | Calidad del reescalado | Качество масштабирования | 업스케일러 품질 | Ölçek yükseltme kalitesi |
| Render resolution | Resolução de renderização | Resolución de renderizado | Разрешение рендеринга | 렌더링 해상도 | İşleme çözünürlüğü |
| Output resolution | Resolução de saída | Resolución de salida | Разрешение вывода | 출력 해상도 | Çıkış çözünürlüğü |
| Frame generation | Geração de quadros | Generación de fotogramas | Генерация кадров | 프레임 생성 | Kare oluşturma |
| Multi-thread rendering | Renderização multi-thread | Renderizado multihilo | Многопоточный рендеринг | 멀티스레드 렌더링 | Çok iş parçacıklı işleme |
| Optimized shaders | Shaders otimizados | Shaders optimizados | Оптимизированные шейдеры | 최적화된 셰이더 | Optimize edilmiş gölgelendiriciler |
| Low latency | Baixa latência | Baja latencia | Низкая задержка | 저지연 모드 | Düşük gecikme |
| Frame-rate cap | Limite de FPS | Límite de FPS | Ограничение FPS | FPS 제한 | FPS sınırı |
| Overlay | overlay | overlay | оверлей | 오버레이 | overlay |
| Performance: High (badge) | Efeito no FPS: alto | Efecto en los FPS: alto | Влияние на FPS: высокое | FPS 영향: 높음 | FPS etkisi: yüksek |
| Career (mode of the game) | Carreira | Carrera | Карьера | 커리어 | Kariyer |
| Moves / Strikes | Golpes / Golpes em pé | Movimientos / Golpes | Приёмы / Удары | 기술 / 타격 | Hareketler / Vuruşlar |
| Low / Medium / High / Ultra / Custom | Baixo / Médio / Alto / Ultra / Personalizado | Bajo / Medio / Alto / Ultra / Personalizado | Низкий / Средний / Высокий / Ультра / Свой | 낮음 / 보통 / 높음 / 울트라 / 사용자 지정 | Düşük / Orta / Yüksek / Ultra / Özel |
| Preset | Predefinição | Perfil | Пресет | 프리셋 | Ön ayar |
| Launcher language | Idioma do launcher | Idioma del launcher | Язык лаунчера | 런처 언어 | Launcher dili |
| Console language | Idioma do console | Idioma de la consola | Язык консоли | 콘솔 언어 | Konsol dili |
| Cheats | Trapaças | Trucos | Читы | 치트 | Hileler |
| Crash (of the game) | o jogo fechou sozinho (not "travou": that is a freeze) | el juego se cerró | вылет | 비정상 종료 | çökme |
| Crash report run | execução de diagnóstico | ejecución de diagnóstico | запуск с диагностикой | 오류 진단 실행 | tanılama çalıştırması |
| Test version / release version | versão de teste / versão de lançamento | versión de prueba / versión de lanzamiento | тестовая версия / релизная версия | 테스트 버전 / 정식 버전 | test sürümü / yayın sürümü |
| Report (sent by a test version) | relatório | reporte | отчет | 보고서 | rapor |
| Report a problem | Relatar um problema | Reportar un problema | Сообщить о проблеме | 문제 신고 | Sorun bildir |
| Log | log | registro | журнал | 로그 | günlük |
| Experimental | Experimental | Experimental | Эксперимент | 실험적 | Deneysel |
| On / Off | Ligado / Desligado | Activado / Desactivado | Вкл. / Выкл. | 켬 / 끔 | Açık / Kapalı |

The badges "Performance: Low ... Very High" say how much a setting changes the FPS, up or down ("Optimized shaders" is High, too, and
makes the game faster). They never mean "high performance".

Settings that a text tells the player to change are written as a path with `>`: Settings > Graphics > Upscaling. Each part is
the word on the button.

Fight words (takedown, clinch, armbar, guillotine, hook ...): the word the game or the UFC's own broadcasts use in your country, even when
that is the English one.
