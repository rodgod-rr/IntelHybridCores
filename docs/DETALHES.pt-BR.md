# IntelHybridCores: detalhes

A referência completa por trás do [LEIA-ME](../README.pt-BR.md): cada opção, como ler os contadores, as medições e como
cada parte funciona no kernel (útil para levar a outra versão do macOS). Inglês: [DETAILS.md](DETAILS.md). Chinês: [DETAILS.zh-CN.md](DETAILS.zh-CN.md).

## Opções em detalhe

**Bateria ↔ tomada:** o boot-arg `hcpower=B,T` (ex.: `hcpower=4,2`) usa o modo B na bateria e T na tomada; `sysctl debug.hc_power="4,2"` liga na hora e `"0"` desliga. O modo só muda quando a fonte muda, então um `debug.hc_mode` manual vale até o próximo plugar/desplugar. Se o modo 4 não estiver disponível, cai para o 3.

**PL1 do pacote (opcional, desligado por padrão; desde a 0.4.0):** muitos BIOS de notebook limitam o PL1 (limite de potência de longa duração) do pacote ao TDP na cópia MMIO do limite RAPL (`MCHBAR + 0x59A0`) e deixam o limite real para o software do fabricante no Windows (o Intel DTT e as ferramentas do fabricante sobem o limite na tomada). O macOS não tem nada disso, então a CPU fica no TDP em carga longa (55 W no i5-13450HX, enquanto o Windows usa 157 W na tomada). O boot-arg `hcpl1=B,T` põe o PL1 do MMIO em B watts na bateria e T watts na tomada:

| Valor | Significado |
|---|---|
| `N` (10–250) | N watts |
| `0` | deixa o valor do BIOS |
| `msr` | copia o PL1 que o BIOS pôs no MSR 0x610 (tira só a trava extra do MMIO, sem inventar número) |

Exemplos: `hcpl1=55,157` (este notebook, igual ao Windows), `hcpl1=0,msr` (BIOS na bateria, valor do MSR na tomada). Sem bateria (desktop), vale o valor da tomada. A CPU obedece ao **menor** entre o limite do MMIO e o do MSR, então subir só um pode não mudar nada; `sysctl debug.hc_pl1_info` mostra os dois, o PL1 efetivo, as travas, o TDP e os níveis de TDP configurável. Para escolher o valor, compare com o Windows (o HWiNFO e o ThrottleStop mostram o PL1 em uso na tomada). Só o PL1 do MMIO é gravado: nunca o MSR, o PL2, as janelas de tempo nem um registrador que o BIOS travou (bit 63). O valor é reaplicado a cada 5 s se algo mudá-lo (repouso). Na hora (root): `sudo sysctl debug.hc_pl1="55,157"` (automático), `="110"` (manual), `="off"` (volta o valor do BIOS). **PL1 maior é mais calor:** em carga total a CPU pode chegar ao TjMax (100 °C neste chip) e se proteger baixando a frequência, como no Windows; use um valor menor na tomada se preferir mais fria.

**HyperThreading:** ligado por padrão; `sysctl debug.hc_smt=0/1` na hora, boot-arg `-hcsmtoff` no boot.

**Throughput (desligado por padrão):** `sysctl debug.hc_tput=1` na hora, boot-arg `-hctput` no boot. O primeiro plano pega primeiro uma thread primária livre de núcleo P, depois um núcleo E, e só então a irmã de HyperThreading de um núcleo P ocupado, então trabalho em lote com muitas threads (compilação, renderização) usa todos os núcleos físicos: um núcleo E livre rende mais que a irmã de um núcleo P que divide a execução com a outra ocupada. Uma thread sozinha continua pegando um núcleo P livre. Precisa do HyperThreading tratado (`smt` no `hc_stat`). Medido no i5-13450HX (6P + 4E, modo 2, na tomada), 10 cópias de um laço de CPU fixo: curto (~10 s) 9,2-10,3 s desligado contra 8,1-8,5 s ligado (~15% mais rápido); sustentado (~30 s, limitado por potência/temperatura) 36,4 s contra 34,1 s na média de 4 rodadas (~6% mais rápido, com variação); ~1 min com ventoinha a 100%: 73,3 s contra 72,0 s (dentro do ruído). O ganho é maior em rajadas curtas, enquanto a CPU ainda roda acima do limite de potência sustentado; quando o pacote fica limitado por potência, em quais núcleos o trabalho roda pesa pouco neste chip de notebook (um chip de desktop, com limite sustentado maior, pode manter mais do ganho). Parcela dos núcleos E nas escolhas do primeiro plano 9-13% -> 27-32%. Uma cópia sozinha: ~30 s 32,4-32,8 s desligado contra 30,3-33,1 s ligado; ~1 min 65,4-68,0 s contra 64,4-71,1 s (sem penalidade). Relatos de outras máquinas: num desktop i7-12700F (8P + 4E, [issue #2](https://github.com/rodgod-rr/IntelHybridCores/issues/2)) a parcela dos núcleos E nas escolhas do primeiro plano foi de 5% para 25%, mas um rebuild limpo no Unreal Engine 5 levou o mesmo tempo (1277,6 s desligado contra 1276,2 s ligado, 934 ações, 12 processos clang) e a diferença num build do ShaderCompileWorker sumiu num controle no mesmo boot. Num notebook i9-13900H (6P + 8E, [issue #1](https://github.com/rodgod-rr/IntelHybridCores/issues/1)), 10 ou 14 cópias de um laço de CPU fixo ficaram dentro de ±1,5% (o ruído entre rodadas), enquanto uma cópia sozinha foi ~8% mais rápida com ele ligado nas 3 rodadas (7,64 s -> 7,02 s). Até agora ele **não** acelera builds saturados em nenhum chip testado: o que os núcleos E acrescentam é mais ou menos compensado pelas irmãs de HyperThreading que deixam de ser usadas. Desligado por padrão; deixe assim a menos que uma medição sua mostre ganho. Os contadores de escolhas exageram quanto o posicionamento muda; `sysctl debug.hc_stat=N` (veja Instalação) mede isso no tempo.

**Totais de núcleos** (`sysctl debug.hc_perf`, boot-arg `hcperf=N`):

| Valor | `hw.perflevel` e rótulos | `hw.physicalcpu(_max)` | `machdep.cpu.core_count` / `cores_per_package` / `logical_per_package` |
|---|---|---|---|
| 0 | do kernel | do kernel | do kernel |
| 1 | corrigidos | núcleos reais | núcleos reais / threads |
| **2** (padrão) | corrigidos | núcleos reais | do kernel |
| 3 | corrigidos | do kernel | núcleos reais / threads |

O padrão é 2 por causa do "Sobre este Mac" (ver Armadilhas).

Outros boot-args: `-hcoff` (desliga tudo), `-hcschedoff` (sem os ganchos do escalonador), `-hcperfoff` (sem `hw.perflevel`, totais e rótulos), `hcpl1=B,T` (PL1 do pacote, veja acima).

## Lendo o `debug.hc_stat`

`state 1` = escalonador instalado; `strict-ok` = modo 4 disponível; `smt` = HyperThreading tratado; `auto` = troca bateria/tomada ligada; `tput` = throughput ligado. Os contadores mostram quantas escolhas foram para o tipo pedido (`bg E/P`, `fg P/E`) e, no primeiro plano em núcleos P, quantas foram para uma thread primária (`smt prim`), para uma secundária com a irmã livre (`sec-free`) ou ocupada (`sec-cont`). `moved` conta as threads de fundo tiradas de um núcleo P: sempre no modo 4, e nos modos 2/3 quando há um núcleo E livre, então um `moved` alto no modo 2 é esperado. O grupo `strict` só conta no modo 4: `refused` (um núcleo P recusou uma thread de fundo da fila compartilhada) e `swapped` (uma thread de fundo foi mandada para um núcleo E em vez de um P). Antes da 0.3.1, o `moved` aparecia dentro do grupo `strict`. Escrever qualquer valor (`sysctl debug.hc_stat=0`) zera os contadores, para medir uma carga só, como um build. Esses contadores contam *escolhas* do escalonador, não tempo: uma thread que fica num núcleo faz poucas escolhas e uma que é preemptada o tempo todo faz muitas, e toda thread de primeiro plano do sistema entra na conta, então eles mostram a direção de uma mudança, não quanto cada tipo de núcleo de fato rodou. Desde a 0.3.1, escrever um número de segundos (`sysctl debug.hc_stat=120`, máx. 3600) também zera os contadores e amostra todas as CPUs a cada 10 ms durante esse tempo; o `hc_stat` passa a terminar com `occ N smp: P a/b (HT pair c) E d/e, E idle while HT pair busy f%`: a média de núcleos P físicos ocupados (de b), de núcleos P com as duas threads de HyperThreading ocupadas, e de núcleos E ocupados (de e), e a fração das amostras em que um núcleo E ficou livre enquanto algum núcleo P rodava duas threads (`running` enquanto amostra). A CPU do próprio amostrador conta como livre, então com todas as CPUs ocupadas as médias saem até uma CPU lógica abaixo. Sem número não há amostragem nem despertar periódico.

## Offsets em outra versão do macOS (0.5.0)

Quando os bytes das instruções do 25G332/25G342 não aparecem, os offsets do escalonador e do modo estrito são lidos das
mesmas instruções, com o deslocamento da estrutura como curinga (ideia do
[fork do adjirade](https://github.com/adjirade/IntelHybridCores)). Cada campo precisa dar um único valor, numa faixa
plausível, em todas as ocorrências; se faltar algo ou houver ambiguidade, aquela parte fica desligada (`state 7`).
`-hcresolve` força o caminho por assinatura mesmo com a tabela batendo, `-hcnoresolve` usa só a tabela.
`sysctl debug.hc_selftest` mostra `ok`/`FAIL`, se cada grupo veio da tabela (`tab`) ou das assinaturas (`sig`) e todos
os offsets em uso. `tools/check-layout.py` confere um kernel antes de atualizar.

## Como funciona (e como reproduzir em outra versão)

Tudo está em [`src/IntelHybridCores.cpp`](../src/IntelHybridCores.cpp). Referências ao código do xnu: [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu), tag `xnu-12377.121.6`.

### 1. Tipo de cada núcleo
CPUID `0x1A` em cada CPU (`mp_rendezvous_no_intrs`): `0x40` = Core (P), `0x20` = Atom (E). CPUID `0xB` dá o x2APIC (núcleo físico), e CPUID `4` dá os caches e quantos CPUs dividem o L2.

### 2. Escalonador
O escalonador do Intel é o `dualq`, que usa `choose_processor_smt` (`sched_prim.c`). Essa função já consulta duas máscaras por pset que, no Intel, ficam sempre zeradas, porque só o controlador de desempenho do ARM as escreve:

- `perfcontrol_cpu_preferred_bitmask` (pset+`0x8a0`): entre os CPUs livres, tenta estes primeiro;
- `perfcontrol_cpu_migration_bitmask` (pset+`0x8a8`): CPUs a evitar, inclusive a dica do último CPU da thread.

O gancho preenche as duas conforme a QoS efetiva da thread (`proc_get_effective_thread_policy(thread, TASK_POLICY_QOS)`), chama o original e zera de novo. Roda com o lock do pset, e qualquer valor é válido para o kernel. Para achar os offsets em outra versão: desmonte `_choose_processor_smt` e procure o `and` da máscara de CPUs ociosos com `0x8a0(%r13)`, seguido do `cpu_preferred_last_chosen` (+`0x10`).

O modo 4 precisa de mais dois ganchos, porque um núcleo P livre puxa da fila comum do `dualq` sem passar pela escolha de CPU:

- **`sched_dualq_choose_thread`**: um P recusa uma thread de fundo da fila. A função é estática; o endereço sai da tabela `_sched_dualq_dispatch` (+`0x30`), conferida pelo `choose_processor` em +`0x58`.
- **`sched_dualq_thread_avoid_processor`** (+`0xf0`): uma thread de fundo que já roda num P é tirada de lá. O kernel a recoloca na fila com `SCHED_REBALANCE`.

### 2b. HyperThreading
O kernel monta a topologia pelos campos "por pacote" do CPUID (folhas 1 e 4). Nos híbridos eles trazem o máximo de ids endereçáveis (`machdep.cpu.logical_per_package` = `cores_per_package` = 128), então o kernel conclui 1 thread por núcleo: cada thread HT vira um núcleo próprio, primário de si mesmo (`processor_primary`), e o `choose_processor_smt` não sabe quais CPUs são irmãs. Essa topologia é montada antes de qualquer kext e fica como está. O IntelHybridCores agrupa os núcleos P pelo id de núcleo do CPUID `0xB` (o menor número de CPU de cada núcleo físico é a primária) e, para o primeiro plano, tira da máscara preferida e põe na de migração cada secundária cuja irmã está despachando ou rodando (`processor->state` ≥ 5).

### 3. `hw.perflevel` e totais
O `kern_mib.c` já registra `hw.perflevel0` **e** `hw.perflevel1`; eles só respondem "1 tipo" porque as funções de máquina do Intel dizem isso. O IntelHybridCores troca o `oid_handler` desses nós (achados a partir de `_sysctl__children`) por um que responde por tipo. Do mesmo jeito troca `hw.physicalcpu(_max)` e `machdep.cpu.core_count` / `cores_per_package` / `logical_per_package`, guardando o tratador original (usado com `debug.hc_perf=0`).

### 4. Monitor de Atividade
O Monitor lê o serviço `cpus` do IODeviceTree e, em cada filho, `cluster-type` (dado `"P"`/`"E"`, o byte `'E'` = Eficiência, `'P'` = Desempenho, `'M'` = um terceiro tipo) e `logical-cpu-id`. Depois **ordena todos os filhos por `logical-cpu-id`**. Num PC, os filhos são os processadores ACPI (`C000@0`, `C00C@38`… o endereço é o x2APIC), e o ACPI costuma declarar mais processadores do que existem; os vazios recebem ids 64+ para irem para o fim da lista.

### 5. Bateria ↔ tomada
O serviço da bateria (`IOPMPowerSource`, ex.: `AppleSmartBattery`) é publicado uma vez só no boot: a notificação de publicação **não** dispara de novo ao plugar ou desplugar. O IntelHybridCores guarda o serviço e lê `ExternalConnected` a cada 5 s (`thread_call`).

### 6. PL1 do pacote
O limite RAPL em MMIO fica em `MCHBAR + 0x59A0` (PL1 nos bits 14:0 com o bit 15 de ligado, PL2 no dword alto, trava no bit 63), com o TDP em `+0x5930`; a unidade de potência vem do MSR 0x606 (1/8 W aqui). O MCHBAR vem da configuração da ponte do host (PCI 0:0.0) em `0x48/0x4C`. A página é mapeada com `IOMemoryDescriptor::withPhysicalAddress`, procurada só pelo temporizador de 5 s (o PCI ainda não foi publicado quando o Lilu carrega o plugin). Só em CPUs GenuineIntel; a parte do PL1 funciona também em CPUs não híbridas.

### Armadilhas (cada uma custou um panic ou um teste falho)

- **"Sobre este Mac" mostra o nome pelo `machdep.cpu.core_count`.** Ele junta o tipo de processador do SMBIOS com esse total e procura numa tabela de CPUs que a Apple vendeu. Com 16 "núcleos" não acha nada e mostra o nome real do CPUID; com o tipo `0x0F01` (Xeon W, comum em configs do OpenCore) e 10 núcleos ele acha o "Xeon W 10-Core" do iMac Pro. Por isso o padrão (`hc_perf=2`) corrige `hw.physicalcpu`, que os programas usam, e deixa o `machdep.cpu.core_count` do kernel. Trocar o `ProcessorType` para um código de Core i5 num SMBIOS de MacBookPro16,1 (que só teve i7/i9) dá CPU "desconhecida".

- **O kernel do Tahoe é compilado com LTO.** `ml_get_cpu_types`, `ml_get_cpu_number_type` e afins foram embutidas no `sysctl_hw_generic` como constantes: desviar essas funções não muda nada. Por isso o IntelHybridCores troca o tratador das sysctls.
- **As sysctls estáticas ficam em `__DATA_CONST`**, que vira somente leitura depois do boot: gravar o `oid_handler` direto dá **panic**. Grave com `MachInfo::setKernelWriting` do Lilu.
- **Argumentos não usados não são passados.** O `thread_select` chama o `choose_thread` só com `(processor, priority)`, porque o original ignora o resto; o terceiro argumento (`prev`) chega com lixo.
- **Recusar uma thread exige `must_idle`.** Se o `choose_thread` devolver nada com a fila cheia, o `thread_select` dá volta sem fim. Marque `processor->must_idle` (+`0x71`), a mesma saída que o kernel usa para threads NO_SMT.
- **Funções que começam com salto relativo** (`ml_cpu_get_info_type`, `ml_cpu_cache_sharing`, `ml_get_cpu_number_type`) não servem para o trampolim do Lilu.
- **Endereço físico não é virtual.** Mapear o MCHBAR com `IOMemoryDescriptor::withAddressRange(pa, ..., kernel_task)` o trata como endereço virtual do kernel e dá panic na primeira leitura; use `withPhysicalAddress`.
- **No zsh, `log` é um comando interno.** Para ler o log do sistema, use `/usr/bin/log show`.
- O log de kexts injetados pelo OpenCore costuma não aparecer no `log show`; por isso o IntelHybridCores guarda as últimas mensagens em `sysctl debug.hc_log`.

## Panther Lake / núcleos LP-E

O Panther Lake adiciona núcleos E de baixo consumo (LP-E) numa ilha de baixo consumo separada (4P + 8E + 4LP-E no
Core Ultra X7 358H). Tudo nesta seção exige o boot-arg `-hclpe`. Os LP-E contam como E (duas faixas, sem guiar o
pset, sem `perflevel2`) sem ele, em chips sem núcleos E comuns (4P + 4LP-E) e quando a parte estrita não conferiu os
offsets do kernel no boot, porque a faixa lê `processor.pset` nos ganchos. O `debug.hc_log` diz qual caso valeu.

### Detecção
Um núcleo Atom (CPUID folha `0x1A` tipo `0x20`) **sem cache L3** (CPUID folha 4 subfolha 3 `EAX == 0`) é LP-E; um
Atom com entrada L3 é E. É a regra do Linux (`hybrid_has_l3`) e do OpenBSD (`identcpu.c`). No X7 358H com os 16 CPUs
online, os índices seguem os ids APIC: P 0–3 (`0xf`), E 4–11 (`0xff0`), LP-E 12–15 (`0xf000`). CPUs offline nunca são
sondados, então `cpus=12` produz `LPE 0x0` e o caminho de duas faixas.

### Política de escalonamento
Com LP-E online as faixas de QoS ficam:

| QoS | Modos normais 1–3 | Modo de baixo consumo 4 |
|---|---|---|
| `MAINTENANCE` (1) | LP-E → E → P | LP-E → E → P |
| `BACKGROUND` (2), `UTILITY` (3) em modos ≥ 3 | E → P → LP-E | LP-E → E → P |
| primeiro plano (unspecified/legacy/user-initiated/user-interactive) | P → E → LP-E | P → E → LP-E |

O modo 4 mantém o fundo estritamente em núcleos classe E (E + LP-E), com a proteção `hcboost`. Um núcleo P só recusa o
fundo se o pset dele tiver um núcleo classe E: cada pset tem a própria fila, e se todos os núcleos dele recusassem, a
thread ficaria à espera de outro pset roubá-la. Pelo mesmo motivo não há um modo "só LP-E". Manter o fundo normal em E evita pôr daemons de boot e fundo comum nos LP-E mais
lentos; os LP-E ficam para manutenção e modos explícitos de baixo consumo. Diferente do EAS do Linux (`intel_pstate`
`hybrid_get_cost`), que carrega LPE primeiro para trabalho leve por ter modelo de capacidade/energia; o OpenBSD
bloqueia LP-E por padrão (`sched_blockcpu`).

O `chHook` preenche as duas máscaras do `choose_processor_smt` por pset: classe 1 recebe `pref = LP-E`, `mig = P | E`
para `MAINTENANCE` ou modo 4, ou `pref = E`, `mig = LP-E` para fundo/utility normal; primeiro plano recebe
`pref = P`, `mig = E | LP-E` (mais irmãs P de HT disputadas e throughput como antes). Uma conferência depois da
chamada corrige a dica ociosa do último CPU para a ordem exata das faixas.

### Processor sets e pset inicial
O XNU cria um pset por objeto de cache LLC. No Panther Lake os núcleos P+E no die 0 dividem um objeto LLC e os LP-E no
die 1 ganham outro, então P+E e LP-E ficam em psets separados. O `choose_processor_smt` varre todos os psets e devolve
um processador que pode pertencer a outro pset que `starting_pset`, com o lock do pset do processador **devolvido**
preso. Por isso a conferência ociosa e o `bestEffCpu` filtram candidatos por `fld(r, kProcPset)` (nunca pelo pset
inicial), e o `avHook` usa o pset do processador atual; devolver um processador sem o lock do seu pset corrompe o
escalonador (panic de ticket lock em `thread_setrun`).

O `choose_starting_pset` normalmente começa a thread no pset do último CPU, o que prendia uma thread de primeiro plano
que caísse em LP-E lá mesmo com núcleos P livres. O kext engancha `_choose_starting_pset` quando há LP-E (prólogo
verificado; o offset de `thread->affinity_set` é lido dos bytes `48 8b 86 <disp32> ... 48 85 c0`, `0x570` no
25G342): classe 2 começa no pset P/P+E; classe 1 no pset LP-E para `MAINTENANCE` e modo 4, e no pset E nos demais.
Threads de tempo real, `affinity_set != NULL` e sistemas sem LP-E ficam como estão. É só uma preferência: o
`choose_processor_smt` ainda percorre `next_pset` quando o primeiro pset não tem candidato.

### perflevel2 e rótulos
O kernel registra estaticamente só `hw.perflevel0` e `hw.perflevel1`; não existe nó `perflevel2` nem em Apple Silicon.
Com LP-E online o kext clona o nó `perflevel1` e seus 11 filhos com `arg1 = 2`, limpa `CTLFLAG_PERMANENT` e
registra os filhos numa lista própria. O nó `hw` não é extensível, então o nó novo é ligado no fim da lista com uma única
escrita, com `MachInfo::setKernelWriting` ligado (o `sysctl_register_oid` não pode rodar ali: pega uma trava que pode
dormir, com as interrupções desligadas). O kext também faz `hw.nperflevels` devolver `3`:
nível 0 = P "Performance", nível 1 = E "Efficiency", nível 2 = LP-E "Low Power". Os totais (`hw.physicalcpu(_max)` e
totais corrigidos de `machdep.cpu`) somam os três níveis. Sem LP-E o layout de dois níveis fica igual.

O Histórico da CPU do Monitor de Atividade não usa perflevels: ele lê o primeiro byte de `cluster-type` em
`IODeviceTree:/cpus`: `'P'` → Desempenho, `'E'` → Eficiência, `'M'` → terceiro tipo, que esta versão do macOS só aceita
para `hw.cpufamily` Apple `0xf76c5b1a` (senão registra `### Unsupported configuration!!`). Por isso os LP-E levam o
rótulo `'E'`. O kext não falsifica `hw.cpufamily`: ele é lido pelo Rosetta, dyld e muitos apps, e o rótulo resultante
seria "Optimized", não LP-E.

### Resultados de teste (Core Ultra X7 358H, macOS 26.7.3 / 25G342, versão original da #7)
4P + 8E + 4LP-E, 16 CPUs lógicas online, `P 0xf E 0xff0 LPE 0xf000`, `hw.nperflevels=3`,
`hw.perflevel0/1/2.physicalcpu = 4 / 8 / 4`, `hw.physicalcpu=16`.

| Verificação | Resultado |
|---|---|
| `debug.hc_selftest` | `ok state 1`, `strict on`, `pset 0x28`, `boundproc 0x4b0` etc. |
| `debug.hc_log` | `CPUs: P 0xf E 0xff0 LPE 0xf000`; `starting_pset hooked, affinity off 0x570`; `scheduler: hooked, mode 2, strict available, pset steering`; `perflevel: 23 nodes + perflevel2`; `perflevel2: LP-E 4 log/4 phys L1d 32768 L2 4194304 x4` |
| Ocioso 8 s, modo 2 na tomada (contadores zerados) | `fg P/E/LPE = 12280/2234/311` (83% / 15% / 2%); `bg LPE/E/P = 30/628/45` (~89% E); `occ ... P 0.72/4 E 0.14/8 LPE 0.02/4`; `tools/cpuuse.c` acompanha a carga |
| Carga total (`rustc`, ~14 núcleos) | 16 CPUs entre 91–99%; `P 373%/400%`, `E 745%/800%`, `LPE 396%/400%`; primeiro plano transborda P/E com ~6% LP-E |
| Boot verboso | fundo E-first mantém daemons de boot no E; a política LP-E-first anterior era ~0,2–0,5 s mais lenta até o WindowServer que `cpus=12` e foi substituída |

Notas de teste: um travamento total durante a compilação de driver de iGPU não deixou log de panic e não teve relação
com o escalonamento de CPU (a base estática `cpus=12` sem LP-E também foi usada para comparação); os LP-E ficam online com boot-args normais e
somem com `cpus=12`.

## Notificações de fonte de energia (todas as CPUs)
A troca bateria/tomada é orientada a eventos em todas as CPUs desde a 0.5.2, substituindo a antiga sondagem de 5 s
descrita acima. General interest no `IOPMPowerSource` (`kIOPMMessageBatteryStatusHasChanged`) e no `IOPMrootDomain`
(`kIOMessageSystemHasPoweredOn` / `kIOMessageSystemWillPowerOn`) disparam a verificação, e um watchdog `thread_call`
de 60 s relê a fonte como reserva; o timer de 5 s do `hcpl1` é separado. Os contadores `ev pwr` / `ev wake` do
`debug.hc_stat` contam callbacks recebidos nessas assinaturas (ticks do watchdog não contam) e zeram com os demais.

O modo automático bateria/tomada fica desligado até que `hcpower=B,T` ou `sysctl debug.hc_power="B,T"` o ligue, com ou
sem LP-E.

O Modo de Baixo Consumo do macOS (Ajustes do Sistema → Bateria) **não** é sincronizado. O powerd cuida dele no user
space e difunde a notificação Darwin `com.apple.system.lowpowermode` / `com.apple.powerd.lowpowermode.*`; nenhuma
propriedade ou mensagem IOKit visível no kernel foi encontrada em `IOPMrootDomain`, `sysctl` ou no binário do kernel
quando ativado. Sincronizar exigiria um pequeno helper de user space gravando um sysctl/IOKit no kext, ou sondar uma
preferência privada.

### Resultados de teste da fonte de energia (Core Ultra X7 358H, macOS 26.7.3 / 25G342, versão original da #7)
| Verificação | Resultado |
|---|---|
| Bateria → tomada | `power battery -> mode 4` e depois `power AC -> mode 2` na hora; `ev pwr` sobe |
| Wake / mensagens do root domain | `ev wake` sobe (23 no primeiro minuto após o boot) |
| Modo de Baixo Consumo ligado | `pmset -g` → `lowpowermode 1`, sem propriedade/mensagem no kernel; `debug.hc_mode` fica 2 |
