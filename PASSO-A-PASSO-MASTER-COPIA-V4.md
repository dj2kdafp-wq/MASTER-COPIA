# Master Copia v4 + instalador — passo a passo

Nome do plugin: **Master Copia** (sem 2K).

## No GitHub (repositório 2k-master-copia)
1. Abra o repositório no navegador.
2. **Add file > Upload files**: arraste `Plugin.cpp` e `instalador.iss` (o Plugin.cpp substitui o antigo).
3. Clique **Commit changes**.
4. Abra a pasta `.github` > `workflows` > `build.yml`.
5. Clique no lápis (editar), apague tudo e cole o conteúdo de `build-novo.yml`.
6. Clique **Commit changes**.
7. Aba **Actions**: espere o build ficar verde (uns 10 min).
8. Clique no build verde, desça até **Artifacts** e baixe **Instalar-Master-Copia**.

## No Windows
9. Descompacte o zip baixado e dê dois cliques em `Instalar-Master-Copia.exe`.
10. Avançar > Instalar > Concluir. Ele instala sozinho na pasta VST3.
11. Abra o Ableton: **Settings > Plug-Ins > Rescan**.
12. Procure em **Plug-Ins > VST3 > DJ 2K > Master Copia**.

## Usar
1. Coloque no Master (ou faixa de voz, com "Modo voz" ligado).
2. Botão único guia: capturar referência (~30 s no refrão) > parar > capturar minha faixa (~30 s) > parar. A EQ entra sozinha.
3. Knobs: **Master** = volume, **Equalização** = força do timbre copiado.
4. Limiter do Ableton depois do plugin. Desative a faixa de referência depois de capturar.
