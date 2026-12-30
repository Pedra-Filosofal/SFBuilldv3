# Cache compartilhado por ação

O cache compartilhado é opcional. Duas cópias do projeto podem usar um diretório comum em um volume montado ou uma réplica do mesmo conteúdo. Cada cópia mantém seu próprio histórico, lock e saídas. O consumidor pode começar sem nenhum arquivo de estado.

## Experimento reproduzível

Em Linux com Python 3 e GCC, execute a demonstração a partir da raiz do pacote.

```sh
python3 examples/shared/demo.py
```

O programa cria duas cópias temporárias de `hello` e compila a receita. A segunda cópia tem acesso somente para leitura ao cache. O teste compara os executáveis byte a byte e executa os dois.

| Etapa | Processos iniciados | Ações importadas | Reusos locais | Ações gravadas |
|---|---:|---:|---:|---:|
| A com cache vazio | 3 | 0 | 0 | 3 |
| B sem histórico | 0 | 3 | 0 | 0 |
| B sem mudanças | 0 | 0 | 3 | 0 |
| B com uma edição | 2 | 0 | 1 | 0 |
| B após reverter a edição | 0 | 2 | 1 | 0 |

## Configuração

Na CLI, use as duas opções em conjunto. Troque o diretório e o identificador de compatibilidade pelos valores do seu projeto. O caminho precisa ser absoluto, canônico, fora da pasta do projeto e sem links simbólicos. Um agente de CI que só consome artefatos pode usar `--cache-read-only`.

```sh
./build --shared-cache=/mnt/sf-cache --cache-scope=hello-linux-x86_64-glibc2.41-gnu-gcc14-sdk1 --stats
./build --shared-cache=/mnt/sf-cache --cache-scope=hello-linux-x86_64-glibc2.41-gnu-gcc14-sdk1 --cache-read-only --stats
```

A API aceita a mesma configuração em `sf_build`, `sf_project` e `sf_native_build`.

```c
SF_Request request = {
    .jobs = 4,
    .cache = true,
    .shared = {
        .directory = "/mnt/sf-cache",
        .scope = "hello-linux-x86_64-glibc2.41-gnu-gcc14-sdk1",
        .read_only = false
    }
};
SF_Report report = sf_native_build(&projeto, request);
```

`.cache = true` ativa o cache local de reparo. O compartilhado funciona também se essa opção estiver desligada. Ao combinar os dois, o motor tenta primeiro o reuso local, depois o reparo local e, por último, a importação compartilhada. Sem resultado utilizável, executa a receita.

**Use um diretório confiável.** Quem grava nesse diretório pode fornecer executáveis. Os checksums detectam danos acidentais e não autenticam os autores. O identificador `scope` estabelece compatibilidade lógica e não controla acesso. Restrinja a escrita no sistema de arquivos. A publicação usa arquivos temporários, substituição por rename e locks de escrita por faixa de chaves. O volume precisa oferecer essas operações entre os participantes. No POSIX, os arquivos temporários e locks têm permissões privadas por padrão. Contas distintas podem usar uma conta de serviço ou uma réplica legível pelos consumidores.

**Cache de grupo no POSIX** — Use `--cache-group` ou `.shared.group_access = true` em todos os produtores. Prefira uma raiz dedicada e vazia pertencente ao grupo autorizado, com modo `2770`. Dentro dela o SFBuild cria diretórios com `2770` e publica registros, objetos e locks com `0660`. O bit setgid mantém o grupo nos novos itens. Se o motor criar a raiz, o grupo vem do diretório pai com setgid ou do processo. Diretórios existentes, ancestrais, entradas privadas preexistentes e o estado local preservam suas permissões. Verifique o grupo da raiz antes de distribuir o acesso. O modo `--cache-read-only` restringe o que o SFBuild faz. Para impor leitura apenas, configure também as permissões do volume.

A `umask` do processo participa das chaves local e compartilhada em POSIX, mesmo com `environment` explícito. O Linux consulta `/proc/thread-self/status`. Se essa informação não estiver disponível, um filho isolado consulta a máscara herdada. A máscara do hospedeiro permanece intacta. Para compartilhar resultados, configure máscaras iguais e políticas de ACL equivalentes nos agentes. A permissão do arquivo armazenado no CAS é independente do modo da saída restaurada.

**Contrato de portabilidade.** Ao definir `scope`, a receita declara independência do caminho absoluto da pasta de trabalho e equivalência de SDK, ABI, plataforma de destino, ferramentas implícitas e configurações relevantes. Troque o identificador se qualquer dessas premissas mudar. Evite compartilhar resultados com caminhos absolutos de depuração, timestamps voláteis ou tuning dependente da CPU sem garantir equivalência. O motor inclui a plataforma hospedeira, o conteúdo do executável invocado, os argumentos, a identidade da toolchain, entradas com suas projeções, saídas ordenadas e o ambiente observado. A chave local continua associada à pasta atual. Ativar, desativar ou mudar o acesso ao cache preserva a chave local. Uma execução ou importação com escopo registra esse vínculo por produto. Um escopo explícito diferente invalida o produto vinculado. Para identificar mudanças de SDK mesmo sem cache, preencha `toolchain.identity`. O motor diferencia FreeBSD, NetBSD, OpenBSD, DragonFly, Android e Linux. No Linux, registra a versão da glibc usada na compilação do motor quando disponível. Outras libcs podem compartilhar a categoria `non-glibc`. Identifique no `scope` a libc, o sistema de destino, a ABI, o SDK e as ferramentas implícitas.

O padrão observa **todo o ambiente**. Diferenças em `PWD`, `HOME`, `PATH` ou na ordem das variáveis podem impedir o compartilhamento. A demonstração fornece aos dois processos um ambiente pequeno e idêntico. Outra opção é selecionar variáveis em `environment` se a receita garantir independência de todas as omitidas. A seleção modifica a chave e preserva o ambiente herdado pelas ferramentas.

## Importação e publicação

1. Para tarefas com depfile GNU ou JSON do MSVC, o motor procura uma lista de dependências a partir das entradas explícitas, da receita e dos nomes presentes nas raízes de busca. Ele relê os arquivos indicados na máquina atual e calcula a chave completa. A lista é uma pista. Uma dependência alterada não autoriza o uso do resultado anterior. Declare todas as raízes mutáveis, inclusive as que podem ganhar headers opcionais.
2. O registro da ação informa os digests e os modos das saídas. O armazenamento endereçado por conteúdo (CAS) usa BLAKE2b-256 dos bytes. Dois arquivos com os mesmos bytes e permissões distintas podem compartilhar um objeto. Para `SF_TREE`, o inventário inclui diretórios vazios, caminhos e modos. Cada arquivo da árvore usa o mesmo CAS.
3. O motor prepara todo o grupo, verifica os objetos, preserva saídas que já correspondem ao registro e só então inicia as substituições. Um registro ausente, incompleto ou danificado causa execução local. Uma falha depois de iniciada a instalação entra no fluxo de rollback. O motor recalcula as chaves importadas em E1 antes de aceitar o build.
4. Depois do commit local, o motor publica os objetos, os inventários de árvores, os registros de ação e as listas de dependências. Falha de publicação gera aviso e preserva o build local aceito. Se duas execuções aceitas produzirem resultados diferentes para a mesma chave, um marcador de conflito bloqueia novas importações dessa chave. Corrija a receita e use um escopo novo.

O diretório `sf3-v1` contém `cas`, `actions`, `deps`, `trees`, `locks` e `conflicts` conforme o uso. O produtor mantém uma lista de dependências por chave de busca. Ele verifica a lista sob lock antes da substituição atômica. Se um registro contiver várias listas, o leitor valida o registro inteiro e usa a primeira. Alternar entre listas pode exigir nova compilação de uma unidade. A chave completa é recalculada com os arquivos locais.

`plan` e consultas não procuram resultados compartilhados. `clean` preserva o cache. `rebuild` e `verify` forçam a execução e só publicam resultados aceitos. Para popular um cache vazio quando o histórico local já está atualizado, use `rebuild`. O modo somente leitura impede a escrita no cache compartilhado, inclusive nessas operações.

| Contador em `SF_Report` e `--json --stats` | Significado |
|---|---|
| `shared_hits` | Tarefas restauradas do cache compartilhado, também contadas em `restored` |
| `shared_misses` | Consultas sem resultado utilizável |
| `shared_stores` | Ações publicadas ou confirmadas no cache após o commit |
| `shared_skipped` | Tarefas pendentes excluídas da consulta por sua política ou ferramenta |

Tarefas com host fixado por `SF_Exec.host`, entradas `SF_STAMP` e ferramentas sem bytes legíveis ficam fora do compartilhamento. O pool aceita cache compartilhado com identidade de execução e escopo de cache explícitos. Depfiles com caminhos não canônicos ou absolutos dentro do projeto não são exportados. As árvores compartilhadas têm limite de 128 níveis abaixo da raiz e exigem, em POSIX, leitura, escrita e travessia dos diretórios pelo proprietário. O transporte é por arquivos. Não há servidor HTTP, coleta automática de objetos órfãos ou autenticação de rede.
