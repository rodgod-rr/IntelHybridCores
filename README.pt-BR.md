# IntelHybridCores

**Núcleos P e E de verdade no macOS Intel (Alder Lake / Raptor Lake / Panther Lake)** · [English](README.md) · [中文](README.zh-CN.md)

O macOS para Intel nunca rodou num Mac híbrido, então trata todos os núcleos de um Alder Lake ou Raptor Lake como iguais.
O kernel já carrega, sem uso, quase tudo que o Apple Silicon usa para separar os núcleos; este plugin do
[Lilu](https://github.com/acidanthera/Lilu) preenche essas peças.

## O que faz

| O quê | Como fica |
|---|---|
| Escalonamento por QoS | Fundo (Spotlight, Time Machine, análise de fotos) nos núcleos E, primeiro plano nos P |
| `hw.nperflevels` / `hw.perflevel0/1` | `2` / "Performance" e "Efficiency", com núcleos e caches reais |
| Monitor de Atividade → Histórico da CPU | "Núcleo 1 — Desempenho" … "Núcleo 13 — Eficiência" |
| HyperThreading dos núcleos P | Primeiro plano evita a irmã de um núcleo P ocupado (como o ITMT do Linux) |
| `hw.physicalcpu` | Número real de núcleos (10 em vez de 16) e "Hyper-Threading: Ativado" |
| Bateria ↔ tomada | O modo troca sozinho (ex.: 4 na bateria, 2 na tomada) |
| PL1 do pacote (opcional) | Tira o limite de potência do BIOS por bateria/tomada (ex.: 55 W → 157 W na tomada, como no Windows) |
| Versões novas do macOS | Offsets do kernel lidos das assinaturas das instruções quando a tabela conhecida não bate |

## Resultados (i5-13450HX, macOS 26.7.2)

Uso por tipo de núcleo, medido com [`tools/cpuuse.c`](tools/cpuuse.c) (100% = um núcleo inteiro ocupado), Mac parado na tomada:

| Cenário | Sem IntelHybridCores (P/E) | Modo 2 (P/E) | Modo 4 (P/E) |
|---|---|---|---|
| 4 laços de fundo | 512% / 30% | 141% / 358% | 95% / 400% |
| 8 laços de fundo | 794% / 147% | 522% / 388% | 95% / 400% |
| 4 de primeiro plano + 8 de fundo | 982% / 316% | 912% / 374% | 544% / 400% |
| 1 laço de primeiro plano | 194% / 0% | 250% / 2% | 192% / 3% |

Sem o IntelHybridCores, o kernel escolhe o CPU livre de menor número, que é sempre um P; os núcleos E quase não trabalham.

Consumo com 8 laços de fundo por 20 s (potência do pacote da CPU):

| | Tomada | Bateria | Trabalho por joule |
|---|---|---|---|
| Modo 2 | 52 W | 30 W | referência |
| Modo 4 | 27 W | 18 W | ~30% menor |

O modo 4 corta a potência pela metade quando há fundo pesado (menos calor e ventoinha, núcleos P livres), mas o fundo demora mais e gasta um pouco mais de energia no total: os núcleos E do Intel em turbo não são tão mais eficientes quanto os do Apple Silicon. Parado, os dois modos ficam iguais (~9,5 W na bateria).

## Modos

`sysctl debug.hc_mode=N` muda na hora; o boot-arg `hcmode=N` define o modo do boot (padrão **2**).

| Modo | Efeito |
|---|---|
| 0 | desligado |
| 1 | fundo e manutenção preferem os núcleos E |
| 2 | 1 + todo o resto prefere os P; fundo que estiver num P migra quando há um E livre |
| 3 | 2 + `utility` (downloads, exportações) prefere os E |
| 4 | 3 + fundo **só** nos E, como no Apple Silicon |

Threads de tempo real (áudio, vídeo) nunca são mexidas. Uma tarefa de fundo promovida acima da prioridade 20 (segurando uma trava de um app em primeiro plano) escapa do modo 4, para não travar esse app.

## Opções

| Boot-arg | Na hora | Padrão | O quê |
|---|---|---|---|
| `hcmode=N` | `debug.hc_mode` | 2 | Modo (tabela acima) |
| `hcpower=B,T` | `debug.hc_power` | desligado | Modo B na bateria, T na tomada |
| `hcboost=N` | `debug.hc_boost` | desligado | Proteção do modo 4: afrouxa o modo estrito depois de N recusas em 100 ms |
| `hcpl1=B,T` | `debug.hc_pl1` | desligado | PL1 do pacote em watts na bateria/tomada (`0` = BIOS, `msr` = copia o MSR 0x610) |
| `-hclpe` | | desligado | Mantém os núcleos LP-E (Panther Lake) como terceira faixa |
| `-hctput` | `debug.hc_tput` | desligado | Throughput: núcleos E antes das irmãs HT dos P |
| `-hcsmtoff` | `debug.hc_smt` | ligado | Cuidado com o HyperThreading |
| `hcperf=N` | `debug.hc_perf` | 2 | Quais totais de núcleos são corrigidos |
| `-hcresolve` / `-hcnoresolve` | | automático | Força os offsets pelas assinaturas / só pela tabela |
| `-hcoff`, `-hcschedoff`, `-hcperfoff` | | | Tudo desligado / sem escalonador / sem `hw.perflevel` e rótulos |

Cada opção está explicada em [docs/DETALHES.pt-BR.md](docs/DETALHES.pt-BR.md).

## Instalação

1. Lilu 1.6.4 ou mais novo, um processador Intel híbrido e o **CpuTopologyRebuild desligado ou com `ctrsmt=off`** (nos
   outros modos dele os núcleos E viram irmãos SMT e a parte do escalonador se desliga, `state 6`).
2. Copie o `IntelHybridCores.kext` para `EFI/OC/Kexts` e adicione em `Kernel → Add` depois do Lilu.
3. Reinicie e confira:

```bash
sysctl debug.hc_selftest debug.hc_stat hw.nperflevels hw.physicalcpu
```

O `hc_selftest` deve começar com `ok`; o `hc_stat`, com `state 1` (escalonador instalado) e `strict-ok` (modo 4
disponível). O `sysctl debug.hc_log` mostra o que foi instalado e por que algo ficou de fora.

## Compatibilidade

Só macOS 26 (Tahoe). CPUs testadas, com a versão que cada uma rodou:

| CPU | Núcleos | Máquina | macOS | Versão | Relato |
|---|---|---|---|---|---|
| i5-13450HX | 6P + 4E | Dell G15 5530 | 26.7.2, 26.7.3 | 0.5.2 | máquina do desenvolvedor |
| i9-13900H | 6P + 8E | notebook | 26.7.3 | 0.2.0 | [#1](https://github.com/rodgod-rr/IntelHybridCores/issues/1) |
| i7-12700F | 8P + 4E | desktop | 26.7.3 | 0.2.0 | [#2](https://github.com/rodgod-rr/IntelHybridCores/issues/2) |
| i5-13400TEF | 6P + 4E | desktop | 26.7.3 | 0.5.0 | [#5](https://github.com/rodgod-rr/IntelHybridCores/issues/5); panic no início do boot, corrigido na 0.5.1 |
| i5-1335U | 2P + 8E | ThinkPad L13 Yoga Gen 4 | 26.7.3 | 0.5.1 | [#6](https://github.com/rodgod-rr/IntelHybridCores/issues/6) |
| i5-12450H | 4P + 4E | Acer Aspire 5 A515-57 | 26.7.3 | 0.5.1 | [XeGfx #14](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/14) |
| i5-1235U | 2P + 8E | ASUS Vivobook 15 X1504ZA | 26.7.4 | 0.5.1 | [XeGfx #10](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/10) |
| i7-1265U | 2P + 8E | Dell Latitude 7430 | 26.7.3 | 0.5.1 | [XeGfx #9](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/9); em uso, sem a saída do autoteste |
| Core Ultra X7 358H | 4P + 8E + 4LP-E | Honor MagicBook Pro 16 | 26.7.3 | #7, original | [#7](https://github.com/rodgod-rr/IntelHybridCores/pull/7); faixa LP-E |

Um i5-12500H (4P + 8E) também roda no macOS 15.8.4 com um port não oficial ([XeGfx #13](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/13));
este build não carrega lá.
Relatos de outras CPUs são bem-vindos: inclua o `debug.hc_selftest` e o `debug.hc_stat`.

Os offsets do kernel são os do 26.7.2 (25G332) e do 26.7.3 (25G342). Em outra versão do macOS 26 eles
são lidos das assinaturas das instruções; o que não se resolver sem ambiguidade fica desligado. Tenha um pendrive de socorro à mão.

## Panther Lake / núcleos LP-E

O Panther Lake adiciona um terceiro tipo de núcleo, os E de baixo consumo (LP-E). O kext os identifica por CPUID
(tipo Atom sem cache L3: CPUID.1A tipo `0x20` e CPUID.4.3 `EAX == 0`, a mesma regra do Linux e do OpenBSD) e os
mantém numa faixa `LPE` separada quando o boot-arg **`-hclpe`** está presente. A faixa vem desligada porque só foi
testada em uma máquina. Sem `-hclpe`, em chips sem núcleos E comuns (4P + 4LP-E) ou se os offsets do kernel de que ela
precisa não forem conferidos no boot, os LP-E contam como E e vale o comportamento de duas faixas.

Com `-hclpe` e LP-E online:

- `MAINTENANCE` (QoS 1) prefere **LP-E → E → P**; `BACKGROUND`/`UTILITY` normais preferem **E → P → LP-E** (boot e
  fundo comum ficam nos E); primeiro plano prefere **P → E → LP-E**. O modo 4 prefere LP-E primeiro e mantém
  o fundo só em núcleos classe E (E + LP-E).
- `hw.nperflevels` é `3`: `hw.perflevel0` Performance (P), `hw.perflevel1` Efficiency (E), `hw.perflevel2` Low Power
  (LP-E). O kernel registra estaticamente só dois nós de perflevel; o kext cria `perflevel2` com LP-E online. O
  Monitor de Atividade rotula LP-E como Efficiency (`E`); o terceiro tipo `M`/Optimized só é aceito para
  `hw.cpufamily` Apple `0xf76c5b1a`.
- P+E e LP-E podem estar em psets separados; as escolhas de `choose_processor_smt` são filtradas pelo pset do
  processador devolvido e o `choose_starting_pset` é guiado por classe (tempo real e affinity sets explícitos não são
  tocados).
- `debug.hc_stat` mostra `LPE`, contadores separados `bg`/`fg`/`utility` e ocupação LP-E; `tools/cpuuse.c` imprime
  `P / E / LPE`.

### Resultados no Panther Lake (Core Ultra X7 358H, macOS 26.7.3)

Medidos por [@laeo](https://github.com/laeo) com a versão original da #7, antes das mudanças da 0.5.2.

4P + 8E + 4LP-E, 16 CPUs lógicas, todas online (`P 0xf E 0xff0 LPE 0xf000`), `hw.nperflevels=3`,
`hw.perflevel0/1/2.physicalcpu = 4 / 8 / 4`:

| Verificação | Resultado |
|---|---|
| `hc_selftest` / `hc_stat` | `ok state 1 strict-ok`, `pset steering`, `perflevel2` registrado (23 nós + perflevel2) |
| Amostra ociosa de 8 s, modo 2 (tomada) | escolhas de primeiro plano `P/E/LPE = 12280/2234/311` (83% / 15% / 2%); fundo `LPE/E/P = 30/628/45` (~89% E); ocupação `P 0.72/4`, `E 0.14/8`, `LPE 0.02/4` |
| Carga total (`rustc`, ~14 núcleos) | 16 CPUs entre 91–99% (`P 373%/400%`, `E 745%/800%`, `LPE 396%/400%`); primeiro plano transborda P/E com ~6% LP-E |

No boot verboso a política E-first mantém os daemons de boot fora dos LP-E; a política LP-E-first anterior deixava o
log de boot visivelmente mais lento que `cpus=12` (~0,2–0,5 s até o WindowServer) e foi substituída pela acima.

## Notificações de fonte de energia (todas as CPUs)

A troca bateria/tomada é orientada a eventos em todas as CPUs desde a 0.5.2, substituindo a antiga sondagem de 5 s da
bateria. O kext registra general interest no `IOPMPowerSource` (`kIOPMMessageBatteryStatusHasChanged`) e no
`IOPMrootDomain` (`kIOMessageSystemHasPoweredOn` / `kIOMessageSystemWillPowerOn`), com um watchdog `thread_call` de
60 s como reserva. O modo automático fica desligado até que `hcpower=B,T` ou
`sysctl debug.hc_power="B,T"` o ligue. `debug.hc_stat` adiciona os contadores de callback `ev pwr` / `ev wake`. O
Modo de Baixo Consumo do macOS (Ajustes do Sistema → Bateria) não é sincronizado: o macOS só o expõe ao user space
(`powerd` / `com.apple.system.lowpowermode`), sem propriedade ou mensagem IOKit visível ao kernel.

### Resultados de teste da fonte de energia (Core Ultra X7 358H, macOS 26.7.3)

| Verificação | Resultado |
|---|---|
| Eventos bateria/tomada | desplugar → `power battery -> mode 4`, plugar → `power AC -> mode 2`; `ev pwr` sobe na hora |
| Wake | `ev wake` sobe com mensagens do `IOPMrootDomain` (23 no primeiro minuto de boot) |
| Modo de Baixo Consumo | ligado (`pmset -g` → `lowpowermode 1`) não gera propriedade nem evento no kernel; `hc_mode` fica em 2 |

## Compilar

```bash
DEPS=/pasta/com/MacKernelSDK+Lilu.kext bash build.sh
```

Binários em [`dist/`](dist), histórico no [CHANGELOG.md](CHANGELOG.md), funcionamento interno em [docs/DETALHES.pt-BR.md](docs/DETALHES.pt-BR.md).

## Contribuidores

Obrigado a todos que testaram, relataram e corrigiram:

- [@adjirade](https://github.com/adjirade): offsets do kernel por assinatura e a proteção contra fome do modo 4 (fork).
- [@lamjiidii1](https://github.com/lamjiidii1): rótulos P/E sem `hw.perflevel1` e o `tools/check-layout.py` (fork).
- [@vikenzo196](https://github.com/vikenzo196): relato do i9-13900H (6P + 8E) com números de consumo e a nota do `ctrsmt=full` (#1).
- [@Unreal-3D](https://github.com/Unreal-3D): relato do i7-12700F (8P + 4E) (#2).
- [@JasonBournehu](https://github.com/JasonBournehu): achou e analisou a corrida no boot corrigida na 0.5.1 (#5).
- [@laeo](https://github.com/laeo): faixa LP-E do Panther Lake, troca bateria/tomada por evento e a documentação em chinês (#7).

## Licença e créditos

MIT, © 2026 Rodrigo Lacerda Rangel Santos. Usa o [Lilu](https://github.com/acidanthera/Lilu) e o
[MacKernelSDK](https://github.com/acidanthera/MacKernelSDK). Os offsets por assinatura e a proteção do modo 4 seguem o
[fork do adjirade](https://github.com/adjirade/IntelHybridCores); os rótulos P/E sem `hw.perflevel1` e o
`check-layout.py` vêm do [fork do lamjiidii1](https://github.com/lamjiidii1/IntelHybridCores). Sem vínculo com a Apple ou a Intel.
