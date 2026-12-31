# Equivalência entre Lean e SFBuild V3

O modelo descreve quais informações bastam para responder a cada pergunta do motor. Uma representação é suficiente para a pergunta quando duas entradas com a mesma representação sempre produzem a mesma resposta.

## Escopo e critério

Priorizamos propriedades que permitem um modelo independente e uma comparação barata com o código de produção. Cada linha identifica a pergunta, as hipóteses e o alcance da evidência. Os **50.760 casos em 25 famílias** medem o domínio executado. A quantidade de casos não determina uma porcentagem do motor provada.

| Evidência | Alcance |
|---|---|
| 🟢 Prova Lean | Vale para todos os valores do modelo que satisfazem as hipóteses do teorema. |
| 🔵 C simbólico | CBMC explora entradas simbólicas nas dimensões e condições indicadas. |
| 🟡 Comparação finita | O modelo e o C respondem à mesma pergunta para cada índice enumerado. |
| ⚪ Aberta | A ligação com o motor em geral ainda requer prova ou experimentos adicionais. |

## Equivalência entre builds

Em [Composition.lean](Composition.lean), uma regra tem uma chave, uma receita, uma operação de instalação e um registro anterior opcional. A chave é suficiente quando receitas com a mesma chave produzem o mesmo valor. Um registro válido exige que **a mesma execução anterior** explique a chave e o produto.

- 🟢 `reuse_iff_sufficient` demonstra a necessidade e a suficiência da chave quando o valor instalado pode ser lido de volta e o registro vem de uma execução real. `mixed_record` dá um contraexemplo com chave 1 e produto 2 para a receita identidade. Ambos existem separadamente, mas nenhuma execução produz esse par.
- 🟢 `reuse_sound` e `incremental_eq_fresh` estendem o resultado a qualquer lista finita de regras válidas executadas com sucesso na mesma ordem. `swap_independent` permite trocar dois produtores que escrevem em posições distintas e não interferem nas leituras um do outro. `trace_equivalent` compõe essas leis para dois produtores e um consumidor, inclusive com os produtores invertidos.
- 🟡 `trace` executa 24 cenários com a API pública em [composition.inc](composition.inc). Varia duas entradas, a perda de um produto e o uso de um ou dois jobs. O incremental parte de um histórico real. O build limpo inverte a declaração dos produtores e o número de jobs. Um terceiro diretório recebe os três produtos exclusivamente do cache compartilhado em modo de leitura. A suíte compara cada byte, verifica certificados, lançamentos, reparos locais e o reuso subsequente. Mudar a entrada de 1 para 3 preserva a saída do produtor, o que permite reutilizar o consumidor.
- ⚪ Resta demonstrar que cada chave do motor captura todas as entradas relevantes da receita, que a execução externa respeita esse contrato e que todas as intercalações reais são equivalentes a ordens válidas. O modelo representa instalações bem-sucedidas e não simula o sistema operacional.

## Contratos por propriedade

| Área | 🟢 Lei em Lean | 🟡 Observação no C e domínio da comparação |
|---|---|---|
| API e núcleo | `kernel_fibers`, `admission_iff`, `factor_two` | `kernel` · 32.768 combinações de evidência, término, confirmação e contexto. Resultado e motivo de `sf_decide` e `sf_accept`. 🔵 Duas saídas com digests simbólicos. |
| Grafo | `reach_exact`, `reach_mono` | `graph` · 512 matrizes de adjacência × 8 seleções de alvos, inclusive laços. Compara rejeição de ciclos e conjunto demandado. Valida a ordem topológica por aresta, sem impor desempate. |
| Observação | `exists_fiber`, `content_fiber`, `stamp_normalization` | `projection` · 512 casos das quatro projeções, entrada gerada ou externa, modo local ou de comparação, disponibilidade, conteúdo, valor e metadados. A descoberta repete a entrada declarada. |
| Execução e escalonamento | `reuse_barrier` | `plan` · 8 DAGs em ordem crescente × 8 seleções × 8 máscaras de produtos ausentes. Compara o fecho dos bloqueios com a fila real de `sfz_execute` em `SF_PLAN`, incluindo proveniência e causa raiz. |
| Processos e SSH | `retain_iff`, `pinned_admissible` | `release` · 16 combinações de ticket, saída temporária e depfile. `host` · 256 combinações de nome, identidade e executável. Valida a admissão sem abrir uma conexão. |
| Distribuição | `pick_sound` | `worker` · 392 estados de dois workers, 1 a 4 slots por worker, todas as ocupações válidas e ambos os desempates. 🔵 Três workers, 1 a 4 slots, toda ocupação válida e três rotações. |
| Publicação | `rollback_pair`, `publish_pair` | `publication` · 32 combinações de presença anterior, instalação e confirmação, com dois arquivos reais. Compara o conteúdo final ou a ausência de cada um. |
| Cache compartilhado | `imported_requires_both`, `no_export`, `bound_scope` | `cache` · 512 combinações de elegibilidade, recibo, leitura e igualdade das chaves em E1, incluindo estados sintéticos. `scope` · 9 pares de escopos. |
| Persistência | `merge_assoc`, `retained` | `history` · 64 combinações de inventário anterior e atualização parcial para três nomes fora de ordem. Grava e relê SF3H, verifica tipos, escopos, marcas provisórias e referências repetidas. |
| Certificados | `claims_exact` | `claim` · 128 formas de vínculo, cardinalidade, descoberta e tipos de duas saídas. A família `session` também emite, salva, carrega e confere SF3C após remover o histórico. |
| Diagnóstico | `group_repair`, `group_append`, `group_reusable`, `group_repairable` | `diagnosis` · 25 pares. `group` · 625 quartetos. Compara o motivo do grupo e o caminho da primeira saída reparável. Uma ação incompatível ou histórico ausente veta o reparo. |
| Consultas de impacto | `reach_exact`, `impact_exact`, `impact_empty` | `impact` · 8.192 casos. Oito DAGs crescentes de três tarefas, oito seleções de alvos, oito máscaras de dependência direta, oito de descoberta sem histórico, consultas diretas e transitivas. Compara os eventos ausente, possível e confirmado. |
| Campo binário | `wire_roundtrip` | `wire` · 300 arquivos com 12 valores, cinco alinhamentos em torno de 4 KiB e zero a quatro bytes disponíveis. 🔵 Leitor de 32 bits, rejeição de truncamento e domínio do escritor em buffer. |
| Sessão | `clean_preserves`, `commit_sound`, `checkpoint_trusted` | `clean` · 9 pares de arquivos ausentes, íntegros ou modificados. `session` · 64 execuções nos modos normal e rápido com duas saídas, mudanças após execução, cancelamento e ticket antes do commit. Compara aceitação, marca provisória, produtos, histórico e verificação independente do certificado anterior. |
| Diário de propriedade | — (modelos `inflightValid` e `inflightCleanable`) | `inflight` · 1.024 casos do parser: listas válidas ordenadas, vazias, duplicadas e fora de ordem; caminho inválido, caminho acima de 65.536 bytes, checksum/magic/truncamento, contagem acima do corpo e acima de 1.000.000. `inflight_clean` · 64 pares de conjuntos claims/histórico para a guarda de `clean`. `inflight_want` · 8 subconjuntos de alvos para confirmar que só produtos `wanted` são gravados. |
| Quarentena do cache e tempo | `later_iff`, `later_irrefl` | `quarantine` · 8 combinações de marcador de conflito, manifesto existente e igualdade dos produtos. `later` · 256 comparações de `timespec` (segundos e nanossegundos negativos e positivos). As duas comparam apenas decisões puras de `sfz_manifest_action` e `sfz_later`; I/O, corrida entre processos e queda de energia continuam fora do modelo. |
| Tradução nativa | `link_order`, `explicit_archive` | `native` · 864 combinações de driver, alvo, modo de arquivo, bibliotecas, ordem de objetos e caminhos de busca. Confere aceitação, grafo gerado, ordem dos argumentos, descoberta, publicação e recompilação forçada. ⚪ Gramáticas de depfiles, MSVC JSON e CLI. |

## Como a evidência é produzida

1. [Kernel.lean](Kernel.lean), [Laws.lean](Laws.lean) e [Composition.lean](Composition.lean) provam leis sobre modelos. Por exemplo, `failure_append` permite combinar verificações de listas de tamanho arbitrário preservando a primeira falha. `reach_exact` relaciona a busca limitada com uma caminhada de até `k + 1` arestas. Para três nós bastam três arestas para testemunhar um ciclo.
2. [Vectors.lean](Vectors.lean) avalia os modelos. [check.py](../../tools/check.py) verifica famílias, índices, unicidade e contagens. Envia somente a família e o índice ao [executável C](conformance.c), compilado contra o header distribuído. Cada caso usa uma codificação própria de campos inteiros. A comparação é exata, linha a linha. O programa C também verifica invariantes internos por asserções.
3. No núcleo, o residual tem seis bits por produto. Representa completude e presença dos dois lados, diferença de ação e diferença de produto. Outros três bits representam conclusão, confirmação e mudança do contexto. Os digests são valores opacos. `normalize` justifica a redução a representantes de igualdade no modelo. A tabela de 64 decisões, 64 falhas e 8 condições globais é extraída das respostas Lean usando `factor_two`.
4. O [harness do núcleo](cbmc/core_harness.c) aplica a tabela ao código de `src/core.inc` para duas saídas, ponteiros válidos e digests simbólicos de 32 bytes. O limite de 33 iterações inclui a saída dos laços. A execução avulsa de `check_core.py` sem tabela omite a comparação simbólica com o Lean.
5. O [segundo harness](cbmc/boundary_harness.c) usa referências aritméticas independentes. Compara `sfz_choose_worker` com a ocupação em doze avos e a distância na rotação. Para `sfz_get32` e `sfz_write32`, compara octetos em base 256, posição, truncamento e o limite de 1.000.000 do escritor. Os campos cabem em uma transferência. Qualquer acesso a I/O nessa verificação falha. O limite geral é 5 e os laços de transferência têm limite 2, contando a saída. As duas verificações mantêm as asserções de desenrolamento. Os tipos básicos, `memcpy` e `memcmp` são modelados.

O gerador, a codificação, os compiladores, a semântica das ferramentas e a correspondência entre os tipos modelados e a ABI fazem parte das hipóteses.

## Casos de regressão

- `diagnosis 19` e `diagnosis 23` combinam uma saída ausente e outra alterada. O motivo e o caminho devem apontar para a primeira divergência reparável. Uma incompatibilidade posterior de ação ou histórico impede o reparo do grupo.
- `host 66` e `host 67` verificam que a declaração e o transporte rejeitam tanto `-` quanto um espaço como host.
- `scope_counterexample` mostra por que o escopo sem vínculo não serve como ponte transitiva. Os escopos 1 e 2 são individualmente compatíveis com 0, mas incompatíveis entre si.

## Reprodução

[Prepare Lean e CBMC](../../docs/desenvolvimento.md#lean-e-cbmc) e execute `python tools/check.py formal` na raiz do repositório. Em Linux, use `python3`. No GitHub Actions, escolha `formal`. As tabelas e os diretórios de trabalho são temporários. Uma divergência imprime os primeiros contraexemplos com família, índice e valores de cada lado.

## Obrigações abertas

Os [testes de execução](../../docs/desenvolvimento.md#fuzzing-incremental-concorrência-e-recuperação) já exercitam falhas de espera e restauração, edições concorrentes e publicadores de cache. A [suíte de parsers](../../docs/desenvolvimento.md#fuzzing-estrutural) cobre sete formatos. Esses experimentos complementam as provas e mantêm as hipóteses abaixo explícitas.

- Estender a ponte simbólica a cardinalidades arbitrárias, grafos maiores e escalonamento concorrente. Os casos de planejamento usam épocas sintéticas. A execução de processos reais na família `session` usa um produtor de dois arquivos.
- Verificar os efeitos de falhas de I/O durante o próprio rollback, quedas de energia, remoção de árvores e disputas entre escritores no cache. A lei de restauração pressupõe sucesso das operações de recuperação.
- Ampliar a verificação das gramáticas de depfiles e JSON, limites dos leitores binários, aliases de caminhos entre plataformas, entrega de sinais, espera e falhas de transporte.
- Os vetores novos cobrem o parser do diário de propriedade e as decisões puras de `clean` e quarentena; não cobrem a corrida entre processos, a publicação real nem a recuperação de um crash.
