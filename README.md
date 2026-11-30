# Xfoil 0.4.0

Homebrew para Nintendo Switch com interface escura e destaque amarelo.
O catálogo pode vir de uma URL HTTPS ou de listas locais paginadas.

Extraia a pasta `switch` do ZIP na raiz do microSD e abra Xfoil pelo
Homebrew Menu. Para listas locais, coloque `catalogo-index.json` e os
arquivos JSON referenciados no índice em `switch/xfoil/`. Pressione Y
para carregar a lista atual e R para alternar entre listas. Use L para
buscar e A para ver os detalhes do arquivo.

O índice local usa o formato `{"catalogs":[{"title":"Lista 1",
"file":"lista-local-001.json"}]}`. Cada lista contém um array `files`.
Os itens usam `title`, `file`, `url`, `size` e exatamente um checksum:
`sha256` ou `md5`. `game` e `game_requirement` são opcionais. As URLs
precisam usar HTTPS.

Na tela de detalhes, A baixa e confere o tamanho e o checksum; B cancela
e guarda o parcial. O download pode ser retomado quando o servidor aceita
HTTP Range. Os arquivos completos ficam em `switch/xfoil/downloads`.

Em um NSP ou XCI conferido, A abre o DBI se ele estiver no cartão e o
Homebrew Menu aceitar o encaminhamento. No DBI, use Browse SD Card e
navegue até `switch/xfoil/downloads` para selecionar e confirmar a
instalação. O Xfoil encaminha ao DBI; a seleção final continua no DBI.

ZR alterna a expiração em 8 horas. Ela vem desligada e só afeta novos
NSP/XCI. A limpeza ocorre ao reabrir o Xfoil com a opção ativa.
