# ocsh — Mini-shell en C

Projet semestriel du module **Systèmes d'Exploitation** (UIR / ESIN) — **Projet 3 : ocsh**.

**Groupe :** Kimko
**Membres :** El Asri Abdelghafour, Aboubaker Chakouri, Ilyas Ouqazzamar, Ahmed Lahrichi

## Description

`ocsh` est un interpréteur de commandes (un *shell*) écrit en C, comme `bash`.
Il affiche un prompt `ocsh>`, lit une commande, la découpe en mots, puis l'exécute
en appelant directement les appels système du noyau (`fork`, `execvp`, `waitpid`,
`dup2`, `pipe`, `chdir`...). Il recommence jusqu'à `quit` ou Ctrl+D.

Le shell utilise des **noms de commandes renommés**, l'opérateur de pipe **`->`**
(au lieu de `|`) et le builtin **`osinfo`**.

## Compiler et lancer

Sous Linux (ou WSL) :

```bash
cd code
make          # compile ocsh.c en un exécutable ocsh
./ocsh        # lance le shell
```

Pour supprimer l'exécutable : `make clean`.
Sans `make` : `gcc ocsh.c -o ocsh`.

### Mode script

```bash
./ocsh demo.ocsh      # exécute le script ligne par ligne
```

### Fichier de démarrage

Au lancement, ocsh exécute les commandes de `~/.ocshrc` s'il existe :

```bash
cp ocshrc_exemple ~/.ocshrc
```

## Commandes

### Builtins (exécutés par ocsh lui-même, sans fork)

| ocsh | bash | Rôle |
|---|---|---|
| `go <dossier>` | `cd` | changer de dossier |
| `path` | `pwd` | afficher le dossier courant |
| `say <texte>` | `echo` | afficher un texte |
| `quit` | `exit` | quitter ocsh |
| `info` | `help` | afficher l'aide |
| `past` | `history` | afficher les commandes déjà tapées |
| `osinfo` | — | afficher `Systèmes d'Exploitation -- UIR/ESIN` |
| `export NOM=VALEUR` | `export` | créer une variable d'environnement |
| `jobs` | `jobs` | lister les processus en arrière-plan |
| `fg [n]` | `fg` | attendre un processus en arrière-plan |

### Alias (traduits vers le vrai programme Linux)

| ocsh | Linux |
|---|---|
| `list` | `ls` |
| `show` | `cat` |
| `copy` | `cp` |
| `move` | `mv` |
| `del` | `rm` |
| `newdir` | `mkdir` |
| `newfile` | `touch` |

Toutes les autres commandes Linux (`wc`, `sleep`, `ps`...) fonctionnent aussi.

### Opérateurs et variables

| Syntaxe | Rôle |
|---|---|
| `cmd > fichier` | écrit la sortie dans le fichier (l'efface d'abord) |
| `cmd >> fichier` | ajoute la sortie à la fin du fichier |
| `cmd < fichier` | lit l'entrée depuis le fichier |
| `cmd1 -> cmd2` | pipe : la sortie de `cmd1` devient l'entrée de `cmd2` |
| `cmd &` | lance la commande en arrière-plan |
| `$VAR`, `${VAR}` | valeur d'une variable d'environnement |
| `$?` | code de retour de la dernière commande |
| `$!` | PID du dernier processus lancé en arrière-plan |
| `$(cmd)` ou `` `cmd` `` | remplacé par ce qu'affiche `cmd` |

### Scripts : if, while, for

Un mot-clé par ligne, comme dans bash. Une condition est vraie si la commande réussit (`$? = 0`).

```
if test -f f.txt          while test -f drapeau.txt      for x in un deux trois
then                      do                             do
    say existe                say tour                       say $x
else                          del drapeau.txt            done
    say absent            done
fi
```

Voir `code/demo.ocsh`.

Ctrl+C arrête la commande en cours sans fermer ocsh.

## Démo

```
ocsh> list
ocsh> go ..
ocsh> path
ocsh> say hello > f.txt
ocsh> show f.txt
ocsh> show f.txt -> wc -l
ocsh> sleep 10 &
ocsh> ps
ocsh> osinfo
ocsh> quit
```

## Jalons réalisés

- **Jalon 1** : boucle REPL, découpage, `fork` → `execvp` → `waitpid`
- **Jalon 2** : builtins, alias, redirections `>` `>>` `<` avec `dup2`
- **Jalon 3** : pipe `->`, arrière-plan `&`, signaux SIGINT et SIGCHLD
- **Jalon 4** : variables `$VAR`, `${VAR}`, `export`, `$?`, `$!`
- **Jalon 5** : substitution `$(...)` et backticks, fichier `~/.ocshrc`, historique avec `past`
  (la complétion avec Tab n'est pas réalisée)
- **Jalon 6** : mode script `./ocsh script.ocsh` avec `if` / `while` / `for`,
  et job control simple avec `jobs` et `fg` (`bg` n'est pas réalisé)

## Contenu du dépôt

```
code/
  ocsh.c          code source commenté
  Makefile        compilation
  demo.ocsh       script de démonstration (Jalon 6)
  ocshrc_exemple  exemple de fichier ~/.ocshrc (Jalon 5)
rapport.pdf     rapport du projet (aussi en report.pdf)
README.md     ce fichier
demo.mp4      vidéo de démonstration
```
