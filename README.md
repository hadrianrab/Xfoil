# Xfoil 0.6.0-dev.7

Homebrew para Nintendo Switch com interface escura e destaque amarelo.
O catálogo pode vir de uma URL HTTPS ou de listas locais paginadas.

Extraia a pasta `switch` do ZIP na raiz do microSD e abra Xfoil pelo
Homebrew Menu. Para o catálogo local, coloque `catalogo-index.json` e os
arquivos JSON referenciados no índice em `switch/xfoil/catalogos/`. Pressione Y
para juntar todas as listas em uma só; a busca com − consulta todos os jogos.
R alterna entre o catálogo local unificado e os servidores configurados.
Segure para cima ou para baixo para percorrer os resultados continuamente.

O índice local usa o formato `{"catalogs":[{"title":"Lista 1",
"file":"lista-local-001.json"}]}`. Cada lista contém um array `files`.
Os itens usam `title`, `file`, `url`, `size` e exatamente um checksum:
`sha256` ou `md5`. `game` e `game_requirement` são opcionais. Para baixar
uma base e sua atualização em sequência, marque ambos com o mesmo
`install_group`; use `install_role: "base"` na base v0 e
`install_role: "update"` na atualização. O Xfoil também reconhece pares
sem esses campos quando compartilham o mesmo Title ID e os nomes indicam
claramente `v0` e `UPDATE`. As URLs precisam usar HTTPS.

Na tela de detalhes, A baixa e confere o tamanho e o checksum; B cancela
e guarda o parcial. A lista mostra o tamanho em unidades decimais (MB/GB),
conforme o catálogo. O título e o nome do arquivo distinguem jogo completo,
atualização e DLC. O item de Breath of the Wild com “UPDATE 1.6” é o arquivo
da atualização, não o jogo base.
Durante o download, a tela mostra percentual, bytes baixados, bytes restantes, velocidade e tempo estimado.

O download pode ser retomado quando o servidor aceita
HTTP Range. Os arquivos completos ficam em `switch/xfoil/downloads`. Parciais
sem atividade são removidos após 24 horas na próxima abertura do app. O prazo
usa o horário do arquivo no microSD e continua valendo após atualizar o Xfoil.
Links do Google Drive precisam estar compartilhados para qualquer pessoa
com o link. A confirmação de download de arquivos grandes é tratada pelo
Xfoil e não usa uma senha configurada no aplicativo.

Em um NSP ou XCI conferido, A instala o título direto pelo Xfoil, sem
passar pelo DBI. A tela de detalhes mostra o destino (microSD por padrão,
X alterna para a memória interna) e o espaço livre; o progresso aparece em
percentual e B cancela, desfazendo o que já foi registrado. O Xfoil confere a
estrutura do pacote, o hash de cada NCA, a lista de conteúdos do CNMT e o
espaço livre antes de registrar o título no menu HOME. Update e DLC só são
instalados se a base já estiver no console (ou vier no mesmo pacote).
Somente jogo, update e DLC são aceitos; nunca firmware ou conteúdo de
sistema. Y abre o DBI como alternativa, caso a instalação direta falhe.

Depois de uma instalação concluída, o Xfoil apaga os arquivos usados da pasta
`switch/xfoil/downloads`. Se algo falhar, os arquivos ficam no microSD.
NSZ ainda não é suportado: só entra depois de implementar e validar a
descompressão.

Quando o catálogo contém a base v0 e o update do mesmo Title ID, marcados
com `install_group`/`install_role` ou claramente identificados nos nomes,
o Xfoil baixa a base e depois o update, conferindo cada arquivo. Para o
Zelda BOTW, a lista local atual contém somente o NSP `UPDATE 1.6`; ela não
contém a base v0.

Catálogo local: coloque o índice e as listas em switch/xfoil/catalogos. Y carrega toda a biblioteca, − busca em todas as listas e esquerda/direita troca de página. O app aceita a organização antiga na raiz de switch/xfoil.

Quando há update vinculado, a opção padrão é Base + update. X alterna para Só a base. O destino interno aparece como emuNAND/NAND.

No catálogo, L marca ou desmarca jogos para a fila e o botão de menos (-) abre a busca.
