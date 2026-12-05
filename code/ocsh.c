/*
 * ocsh — Mini-shell en C (version complète : Jalons 1 à 6)
 *
 * Ce que fait ce programme, pour chaque ligne de commande :
 *   1. Il lit la ligne (au clavier, dans ~/.ocshrc ou dans un script)
 *   2. Il remplace les substitutions $(...) et `...` (Jalon 5)
 *   3. Il découpe la ligne en mots (strtok)
 *   4. Il repère & à la fin (arrière-plan), puis remplace les VARIABLES ($VAR, $?, $!)
 *   5. S'il y a un PIPE  ->  il relie deux commandes avec un tube
 *   6. Il repère les REDIRECTIONS  >  >>  <  et les branche avec dup2
 *   7. Si c'est un BUILTIN, ocsh l'exécute lui-même (sans fork)
 *   8. Il traduit les ALIAS (list -> ls, show -> cat...)
 *   9. Il exécute la commande : fork -> execvp -> waitpid (sauf avec &)
 *   + SIGNAUX : Ctrl+C (SIGINT) ne tue pas ocsh, SIGCHLD évite les zombies
 *
 * Builtins : osinfo, quit, say, path, go, info, past, export, jobs, fg
 * Alias    : list, show, copy, move, del, newdir, newfile
 *
 * Jalon 1 : boucle REPL, fork, execvp, waitpid
 * Jalon 2 : builtins, alias, redirections
 * Jalon 3 : pipe ->, arrière-plan &, signaux SIGINT et SIGCHLD
 * Jalon 4 : variables $VAR, ${VAR}, export, $?, $!
 * Jalon 5 : substitution $(...) et `...`, fichier ~/.ocshrc, historique (past)
 * Jalon 6 : mode script  ./ocsh script.ocsh  avec if / while / for,
 *           et job control simple : jobs, fg
 *
 * Compiler : make   (ou : gcc ocsh.c -o ocsh)
 * Lancer   : ./ocsh                 (mode interactif)
 *            ./ocsh script.ocsh     (mode script)
 */

#include <stdio.h>      /* printf, fgets, fflush */
#include <string.h>     /* strcspn, strtok, strcmp, strcpy */
#include <unistd.h>     /* fork, execvp, getcwd, chdir */
#include <stdlib.h>     /* exit */
#include <sys/wait.h>   /* waitpid */
#include <fcntl.h>      /* open, O_WRONLY, O_CREAT, O_TRUNC, O_APPEND */
#include <signal.h>     /* signal, sigaction, SIGINT, SIGCHLD */

#define TAILLE 1024                 /* taille maximale d'une ligne */

/* ===== Historique (past) et sauvegarde de l'écran (redirections) ===== */
char historique[100][TAILLE];       /* les commandes déjà tapées */
int nb_hist = 0;                    /* nombre de commandes dans l'historique */
int sauve_in  = -1;                 /* copie du vrai clavier (0), pour le remettre */
int sauve_out = -1;                 /* copie du vrai écran (1), pour le remettre */

/* ===== Processus lancés en arrière-plan (avec &) ===== */
pid_t fond[64];                     /* leurs PID */
int nb_fond = 0;                    /* combien il y en a */

/* ===== SIGCHLD : appelée automatiquement quand un enfant se termine =====
 * On récupère les enfants lancés avec & qui sont terminés, avec waitpid,
 * pour qu'ils ne restent pas ZOMBIES. WNOHANG = ne pas attendre. */
void gerer_sigchld(int sig) {
    (void)sig;
    for (int k = 0; k < nb_fond; k++) {
        if (fond[k] > 0 && waitpid(fond[k], NULL, WNOHANG) > 0) {
            fond[k] = 0;            /* cet enfant est récupéré */
        }
    }
}

/* ===== JALON 4 : variables ===== */
int dernier_code = 0;               /* code de retour de la dernière commande ($?) */
pid_t dernier_fond = 0;             /* PID du dernier processus lancé avec & ($!) */

/* Remplace les variables dans args par leur valeur :
 *   $?      -> le code de retour de la dernière commande
 *   $!      -> le PID du dernier processus lancé en arrière-plan
 *   ${NOM}  -> la valeur de la variable NOM
 *   $NOM    -> la valeur de la variable NOM
 * Une variable qui n'existe pas devient un mot vide, comme dans bash. */
void remplacer_variables(char **args) {
    static char texte_code[16];     /* static : le texte doit rester valable */
    static char texte_fond[16];     /* après la fin de la fonction */

    for (int k = 0; args[k] != NULL; k++) {
        if (args[k][0] != '$' || args[k][1] == '\0') {
            continue;                               /* pas une variable */
        }

        if (strcmp(args[k], "$?") == 0) {
            snprintf(texte_code, sizeof(texte_code), "%d", dernier_code);
            args[k] = texte_code;
        } else if (strcmp(args[k], "$!") == 0) {
            snprintf(texte_fond, sizeof(texte_fond), "%d", (int)dernier_fond);
            args[k] = texte_fond;
        } else {
            char nom[128];
            if (args[k][1] == '{') {                /* ${NOM} : garder ce qui est entre { et } */
                strncpy(nom, args[k] + 2, sizeof(nom) - 1);
                nom[sizeof(nom) - 1] = '\0';
                nom[strcspn(nom, "}")] = '\0';
            } else {                                /* $NOM : tout ce qui suit le $ */
                strncpy(nom, args[k] + 1, sizeof(nom) - 1);
                nom[sizeof(nom) - 1] = '\0';
            }
            char *valeur = getenv(nom);             /* chercher dans l'environnement */
            args[k] = (valeur != NULL) ? valeur : "";
        }
    }
}

/* Transforme le statut de waitpid en code de retour (pour $?) */
int code_retour(int statut)
{
    if (WIFEXITED(statut))
        return WEXITSTATUS(statut);                     /* l'enfant a fait exit(n) */
    if (WIFSIGNALED(statut))
        return 128 + WTERMSIG(statut);                  /* tué par un signal : Ctrl+C = 130 */
    return 1;
}

/* ===== ALIAS : traduire le nom ocsh en vrai programme Linux ===== */
void traduire_alias(char **args) {
    if (strcmp(args[0], "list") == 0)     args[0] = "ls";
    if (strcmp(args[0], "show") == 0)     args[0] = "cat";
    if (strcmp(args[0], "copy") == 0)     args[0] = "cp";
    if (strcmp(args[0], "move") == 0)     args[0] = "mv";
    if (strcmp(args[0], "del") == 0)      args[0] = "rm";
    if (strcmp(args[0], "newdir") == 0)   args[0] = "mkdir";
    if (strcmp(args[0], "newfile") == 0)  args[0] = "touch";
}

/* ===== Remettre l'écran et le clavier après une redirection ===== */
void remettre_ecran(void) {
    if (sauve_out != -1) {
        fflush(stdout);                 /* finir d'écrire dans le fichier */
        dup2(sauve_out, 1);             /* 1 redevient l'écran */
        close(sauve_out);
        sauve_out = -1;
    }
    if (sauve_in != -1) {
        dup2(sauve_in, 0);              /* 0 redevient le clavier */
        close(sauve_in);
        sauve_in = -1;
    }
}

/* ===== JALON 5 : substitution de commande =====
 * Exécute une commande simple (ex : "ls" ou "whoami") et range ce qu'elle
 * affiche dans resultat. Même mécanisme que le pipe : un tube, un fork,
 * l'enfant écrit dans le tube, le parent lit. */
void capturer_commande(char *commande, char *resultat, int taille) {
    char copie[TAILLE];
    char *mots[64];
    int n = 0;

    resultat[0] = '\0';
    strncpy(copie, commande, TAILLE - 1);
    copie[TAILLE - 1] = '\0';
    char *mot = strtok(copie, " ");
    while (mot != NULL && n < 63) {
        mots[n] = mot;
        n++;
        mot = strtok(NULL, " ");
    }
    mots[n] = NULL;
    if (n == 0) {
        return;
    }
    traduire_alias(mots);

    int tube[2];
    pipe(tube);
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        dup2(tube[1], 1);               /* la sortie de la commande va dans le tube */
        close(tube[0]);
        close(tube[1]);
        execvp(mots[0], mots);
        exit(127);
    }
    close(tube[1]);                     /* le parent ne fait que lire */
    int total = 0, lu;
    while (total < taille - 1
           && (lu = read(tube[0], resultat + total, taille - 1 - total)) > 0) {
        total += lu;
    }
    resultat[total] = '\0';
    close(tube[0]);
    waitpid(pid, NULL, 0);

    /* comme bash : les retours à la ligne deviennent des espaces,
     * et ceux de la fin sont supprimés */
    for (int k = 0; k < total; k++) {
        if (resultat[k] == '\n') resultat[k] = ' ';
    }
    while (total > 0 && resultat[total - 1] == ' ') {
        resultat[--total] = '\0';
    }
}

/* Remplace chaque $(commande) ou `commande` de la ligne par ce que la
 * commande affiche. Ex : "say je suis $(whoami)" -> "say je suis abdlg" */
void substituer(char *ligne) {
    for (int tour = 0; tour < 20; tour++) {
        char *debut = strstr(ligne, "$(");
        char *fin = NULL;
        int taille_debut = 2;
        if (debut != NULL) {
            fin = strchr(debut + 2, ')');
        } else {
            debut = strchr(ligne, '`');
            taille_debut = 1;
            if (debut != NULL) {
                fin = strchr(debut + 1, '`');
            }
        }
        if (debut == NULL || fin == NULL) {
            return;                     /* plus rien à remplacer */
        }

        char commande[TAILLE], resultat[TAILLE], nouvelle[TAILLE];
        int lg = fin - (debut + taille_debut);
        strncpy(commande, debut + taille_debut, lg);
        commande[lg] = '\0';
        capturer_commande(commande, resultat, TAILLE);

        *debut = '\0';                  /* ligne = ce qui est avant */
        snprintf(nouvelle, TAILLE, "%s%s%s", ligne, resultat, fin + 1);
        strcpy(ligne, nouvelle);
    }
}

/* ======================================================================
 * EXÉCUTER UNE LIGNE : tout le travail du shell pour une commande.
 * Appelée par la boucle interactive, par ~/.ocshrc et par les scripts.
 * Renvoie 1 si l'utilisateur a tapé quit, 0 sinon.
 * ====================================================================== */
int executer_ligne(const char *texte) {
    /* ===== 1. LIGNE ===== */
    char ligne[TAILLE];                       /* copie modifiable de la ligne */
    char *args[64];                           /* tableau de mots : args[0] = commande */
    strncpy(ligne, texte, TAILLE - 1);
    ligne[TAILLE - 1] = '\0';
    ligne[strcspn(ligne, "\n")] = '\0';      /* enlever le \n */

    remettre_ecran();                         /* au cas où une redirection est restée */

    /* garder une copie dans l'historique AVANT strtok (strtok modifie ligne) */
    if (ligne[0] != '\0' && nb_hist < 100) {
        strcpy(historique[nb_hist], ligne);
        nb_hist++;
    }

    /* ===== 1bis. SUBSTITUTION (Jalon 5) : $(commande) et `commande` ===== */
    substituer(ligne);

    /* ===== 2. DÉCOUPER EN MOTS ===== */
    int n = 0;
    char *mot = strtok(ligne, " ");
    while (mot != NULL) {
        args[n] = mot;
        n++;
        mot = strtok(NULL, " ");
    }
    args[n] = NULL;

    if (n == 0) {                             /* ligne vide */
        return 0;
    }

    /* ===== 3. ARRIÈRE-PLAN : & à la fin ? ===== */
    int arriere_plan = 0;
    if (strcmp(args[n - 1], "&") == 0) {
        arriere_plan = 1;                     /* on retient : ne pas attendre */
        args[n - 1] = NULL;                   /* on enlève & de args */
        n--;
        if (n == 0) {
            return 0;
        }
    }

    /* ===== 3bis. VARIABLES (Jalon 4) : $VAR, ${VAR}, $?, $! ===== */
    remplacer_variables(args);

    /* ===== 4. PIPE : cmd1 -> cmd2 ===== */
    int pos_pipe = -1;
    for (int k = 0; args[k] != NULL; k++) {   /* chercher -> */
        if (strcmp(args[k], "->") == 0) {
            pos_pipe = k;
            break;
        }
    }
    if (pos_pipe != -1) {
        /* 4a. Couper en deux commandes */
        args[pos_pipe] = NULL;                /* -> devient NULL : fin de cmd1 */
        char **cmd1 = args;                   /* ex : [show, f.txt] */
        char **cmd2 = &args[pos_pipe + 1];    /* ex : [wc, -l] */
        if (cmd1[0] == NULL || cmd2[0] == NULL) {
            printf("Erreur : pipe incomplet\n");
            return 0;
        }
        traduire_alias(cmd1);                 /* show -> cat */
        traduire_alias(cmd2);

        /* 4b. Créer le tube : tube[1] = écrire, tube[0] = lire */
        int tube[2];
        pipe(tube);

        /* 4c. Enfant 1 : sa sortie (1) va dans le tube */
        pid_t p1 = fork();
        if (p1 == 0) {
            signal(SIGINT, SIG_DFL);          /* Ctrl+C peut l'arrêter */
            dup2(tube[1], 1);                 /* 1 = bout d'écriture du tube */
            close(tube[0]);
            close(tube[1]);
            execvp(cmd1[0], cmd1);
            printf("Erreur : commande introuvable\n");
            exit(1);
        }

        /* 4d. Enfant 2 : son entrée (0) vient du tube */
        pid_t p2 = fork();
        if (p2 == 0) {
            signal(SIGINT, SIG_DFL);
            dup2(tube[0], 0);                 /* 0 = bout de lecture du tube */
            close(tube[0]);
            close(tube[1]);
            execvp(cmd2[0], cmd2);
            printf("Erreur : commande introuvable\n");
            exit(1);
        }

        /* 4e. Parent : fermer le tube (sinon cmd2 attend pour toujours),
         *     puis attendre les deux enfants */
        close(tube[0]);
        close(tube[1]);
        int statut_pipe;
        waitpid(p1, NULL, 0);
        waitpid(p2, &statut_pipe, 0);
        dernier_code = code_retour(statut_pipe);   /* $? = code de la 2e commande */
        return 0;
    }

    /* ===== 5. REDIRECTIONS :  >  >>  <  ===== */
    /* 5a. Repérer les symboles et le nom du fichier, et les enlever de args */
    char *fichier_sortie = NULL;              /* fichier après > ou >> */
    char *fichier_entree = NULL;              /* fichier après < */
    int ajout = 0;                            /* 1 si >> (ajouter à la fin) */
    int erreur = 0;
    int i = 0, j = 0;
    while (args[i] != NULL) {
        if (strcmp(args[i], ">") == 0 || strcmp(args[i], ">>") == 0
            || strcmp(args[i], "<") == 0) {
            if (args[i + 1] == NULL) {        /* ex : "say hello >" sans fichier */
                printf("Erreur : il manque le nom du fichier\n");
                erreur = 1;
                break;
            }
            if (strcmp(args[i], "<") == 0) {
                fichier_entree = args[i + 1];
            } else {
                fichier_sortie = args[i + 1];
                ajout = (strcmp(args[i], ">>") == 0);
            }
            i = i + 2;                        /* sauter le symbole ET le fichier */
        } else {
            args[j] = args[i];                /* garder ce mot */
            j++;
            i++;
        }
    }
    args[j] = NULL;                           /* nouvelle fin du tableau */
    n = j;
    if (erreur || n == 0) {
        return 0;
    }

    /* 5b. Brancher le fichier sur l'écran (1) ou le clavier (0) avec dup2 */
    if (fichier_sortie != NULL) {
        int fd;
        if (ajout) {
            fd = open(fichier_sortie, O_WRONLY | O_CREAT | O_APPEND, 0644);
        } else {
            fd = open(fichier_sortie, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        }
        if (fd < 0) {
            printf("Erreur : impossible d'ouvrir %s\n", fichier_sortie);
            return 0;
        }
        fflush(stdout);
        sauve_out = dup(1);                   /* garder une copie du vrai écran */
        dup2(fd, 1);                          /* 1 pointe maintenant vers le fichier */
        close(fd);
    }
    if (fichier_entree != NULL) {
        int fd = open(fichier_entree, O_RDONLY);
        if (fd < 0) {
            printf("Erreur : fichier introuvable %s\n", fichier_entree);
            return 0;
        }
        sauve_in = dup(0);                    /* garder une copie du vrai clavier */
        dup2(fd, 0);                          /* 0 pointe maintenant vers le fichier */
        close(fd);
    }

    /* ===== 6. BUILTINS : exécutés par ocsh lui-même, AVANT le fork ===== */

    dernier_code = 0;                          /* un builtin réussit : $? = 0 */

    /* export NOM=VALEUR (Jalon 4) : créer ou changer une variable.
     * C'est un builtin : si un enfant faisait setenv, seul l'enfant
     * aurait la variable, pas ocsh. */
    if (strcmp(args[0], "export") == 0) {
        char *egal = (args[1] != NULL) ? strchr(args[1], '=') : NULL;
        if (egal == NULL) {
            printf("export : usage  export NOM=VALEUR\n");
            dernier_code = 1;
            return 0;
        }
        *egal = '\0';                             /* "NOM=VALEUR" -> "NOM" et "VALEUR" */
        setenv(args[1], egal + 1, 1);             /* 1 = remplacer si elle existe déjà */
        return 0;
    }

    /* jobs (Jalon 6) : lister les processus encore en arrière-plan */
    if (strcmp(args[0], "jobs") == 0) {
        for (int k = 0; k < nb_fond; k++) {
            if (fond[k] > 0) {
                printf("[%d] %d  en cours\n", k + 1, (int)fond[k]);
            }
        }
        return 0;
    }

    /* fg (Jalon 6) : ramener un processus au premier plan = l'attendre */
    if (strcmp(args[0], "fg") == 0) {
        int num = -1;
        if (args[1] != NULL) {
            num = atoi(args[1]) - 1;              /* fg 2 -> le job [2] */
        } else {
            for (int k = 0; k < nb_fond; k++) {   /* sinon le dernier encore actif */
                if (fond[k] > 0) num = k;
            }
        }
        if (num < 0 || num >= nb_fond || fond[num] <= 0) {
            printf("fg : aucun job\n");
            dernier_code = 1;
            return 0;
        }
        pid_t p = fond[num];
        fond[num] = 0;                            /* SIGCHLD ne doit plus le prendre */
        printf("%d\n", (int)p);
        int statut;
        if (waitpid(p, &statut, 0) > 0) {
            dernier_code = code_retour(statut);
        }
        return 0;
    }

    /* osinfo : afficher le message demandé par le prof */
    if (strcmp(args[0], "osinfo") == 0) {
        printf("Systèmes d'Exploitation -- UIR/ESIN\n");
        return 0;                             /* revenir au prompt, sans fork */
    }

    /* quit (= exit) : sortir d'ocsh */
    if (strcmp(args[0], "quit") == 0) {
        return 1;                             /* demander à main d'arrêter la boucle */
    }

    /* say (= echo) : afficher les mots après "say" */
    if (strcmp(args[0], "say") == 0) {
        int k = 1;                            /* on saute args[0] = "say" */
        while (args[k] != NULL) {
            printf("%s ", args[k]);
            k++;
        }
        printf("\n");
        return 0;
    }

    /* path (= pwd) : afficher le dossier courant */
    if (strcmp(args[0], "path") == 0) {
        char dossier[1024];
        getcwd(dossier, 1024);                /* récupérer le dossier courant */
        printf("%s\n", dossier);
        return 0;
    }

    /* go (= cd) : changer le dossier d'ocsh LUI-MÊME */
    if (strcmp(args[0], "go") == 0) {
        if (args[1] == NULL) {                /* "go" tout seul */
            printf("go : il manque le dossier\n");
        } else if (chdir(args[1]) != 0) {     /* chdir renvoie 0 si ça marche */
            printf("go : dossier introuvable\n");
        }
        return 0;
    }

    /* info (= help) : afficher l'aide */
    if (strcmp(args[0], "info") == 0) {
        printf("Commandes ocsh :\n");
        printf("  go <dossier>  changer de dossier\n");
        printf("  path          afficher le dossier courant\n");
        printf("  say <texte>   afficher un texte\n");
        printf("  past          afficher l'historique\n");
        printf("  osinfo        informations sur le cours\n");
        printf("  export N=V    créer une variable ($N, ${N}, $?, $!)\n");
        printf("  jobs, fg [n]  voir / attendre les processus en arrière-plan\n");
        printf("  $(cmd)        remplacé par ce qu'affiche cmd\n");
        printf("  Script : ./ocsh script.ocsh  (if / while / for)\n");
        printf("  info          afficher cette aide\n");
        printf("  quit          quitter ocsh\n");
        return 0;
    }

    /* past (= history) : afficher les commandes déjà tapées */
    if (strcmp(args[0], "past") == 0) {
        int k = 0;
        while (k < nb_hist) {
            printf("%d  %s\n", k + 1, historique[k]);
            k++;
        }
        return 0;
    }

    /* ===== 7. ALIAS : traduire le nom ocsh en vrai programme Linux ===== */
    traduire_alias(args);

    /* ===== 8. COMMANDES EXTERNES : fork -> execvp -> waitpid ===== */
    /* L'enfant hérite des redirections faites par le parent (dup2 ci-dessus) */
    pid_t pid = fork();                       /* créer une copie d'ocsh */

    if (pid == 0) {
        /* ENFANT : il devient la commande */
        signal(SIGINT, SIG_DFL);              /* Ctrl+C peut arrêter la commande */
        execvp(args[0], args);
        printf("Erreur : commande introuvable\n");   /* seulement si execvp échoue */
        exit(1);
    } else if (arriere_plan) {
        /* PARENT avec & : il n'attend PAS, il revient tout de suite au prompt */
        printf("[%d] en arrière-plan\n", (int)pid);
        dernier_fond = pid;                    /* pour $! */
        dernier_code = 0;
        if (nb_fond < 64) {
            fond[nb_fond] = pid;              /* SIGCHLD le récupérera plus tard */
            nb_fond++;
        }
    } else {
        /* PARENT sans & : ocsh attend la fin de l'enfant */
        int statut;
        waitpid(pid, &statut, 0);
        dernier_code = code_retour(statut);    /* pour $? */
    }

    return 0;
}

/* ======================================================================
 * JALON 6 : MODE SCRIPT  (if / while / for)
 * Syntaxe, un mot-clé par ligne, comme bash :
 *     if CMD          while CMD          for VAR in a b c
 *     then            do                 do
 *       ...             ...                ...
 *     else            done               done
 *       ...
 *     fi
 * Une condition est vraie si la commande réussit ($? = 0).
 * ====================================================================== */

/* enlève les espaces au début et à la fin */
char *nettoyer(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    int lg = strlen(s);
    while (lg > 0 && (s[lg - 1] == ' ' || s[lg - 1] == '\t' || s[lg - 1] == '\r'
                      || s[lg - 1] == '\n')) {
        s[--lg] = '\0';
    }
    return s;
}

int commence_par(const char *s, const char *mot) {
    return strncmp(s, mot, strlen(mot)) == 0;
}

/* Cherche le "fi" (ou le "done") qui ferme le bloc ouvert à la ligne debut,
 * en tenant compte des blocs imbriqués. Pour un if, note aussi le "else". */
int trouver_fin(char **lignes, int debut, int fin, int est_if, int *pos_else) {
    int profondeur = 0;
    if (pos_else) *pos_else = -1;
    for (int i = debut; i < fin; i++) {
        char *l = lignes[i];
        if (commence_par(l, "if ") ) {
            if (est_if) profondeur++;
        } else if (commence_par(l, "while ") || commence_par(l, "for ")) {
            if (!est_if) profondeur++;
        } else if (est_if && strcmp(l, "fi") == 0) {
            profondeur--;
            if (profondeur == 0) return i;
        } else if (!est_if && strcmp(l, "done") == 0) {
            profondeur--;
            if (profondeur == 0) return i;
        } else if (est_if && strcmp(l, "else") == 0 && profondeur == 1) {
            if (pos_else) *pos_else = i;
        }
    }
    return -1;
}

/* Exécute les lignes [debut, fin[ du script. Renvoie 1 si quit. */
int executer_bloc(char **lignes, int debut, int fin) {
    int i = debut;
    while (i < fin) {
        char *l = lignes[i];

        if (l[0] == '\0' || l[0] == '#') {          /* ligne vide ou commentaire */
            i++;
            continue;
        }

        /* ---- if CMD / then / else / fi ---- */
        if (commence_par(l, "if ")) {
            int pos_else;
            int pos_fi = trouver_fin(lignes, i, fin, 1, &pos_else);
            if (pos_fi < 0 || i + 1 >= fin || strcmp(lignes[i + 1], "then") != 0) {
                printf("Erreur de script ligne %d : if sans then / fi\n", i + 1);
                return 0;
            }
            if (executer_ligne(l + 3)) return 1;     /* la condition */
            if (dernier_code == 0) {
                int fin_then = (pos_else >= 0) ? pos_else : pos_fi;
                if (executer_bloc(lignes, i + 2, fin_then)) return 1;
            } else if (pos_else >= 0) {
                if (executer_bloc(lignes, pos_else + 1, pos_fi)) return 1;
            }
            i = pos_fi + 1;
            continue;
        }

        /* ---- while CMD / do / done ---- */
        if (commence_par(l, "while ")) {
            int pos_done = trouver_fin(lignes, i, fin, 0, NULL);
            if (pos_done < 0 || i + 1 >= fin || strcmp(lignes[i + 1], "do") != 0) {
                printf("Erreur de script ligne %d : while sans do / done\n", i + 1);
                return 0;
            }
            int tours = 0;
            while (1) {
                if (executer_ligne(l + 6)) return 1; /* la condition */
                if (dernier_code != 0) break;          /* fausse : on sort */
                if (executer_bloc(lignes, i + 2, pos_done)) return 1;
                if (++tours >= 10000) {               /* sécurité : boucle infinie */
                    printf("while : arrêt après 10000 tours\n");
                    break;
                }
            }
            i = pos_done + 1;
            continue;
        }

        /* ---- for VAR in a b c / do / done ---- */
        if (commence_par(l, "for ")) {
            int pos_done = trouver_fin(lignes, i, fin, 0, NULL);
            if (pos_done < 0 || i + 1 >= fin || strcmp(lignes[i + 1], "do") != 0) {
                printf("Erreur de script ligne %d : for sans do / done\n", i + 1);
                return 0;
            }
            char entete[TAILLE];
            strncpy(entete, l, TAILLE - 1);
            entete[TAILLE - 1] = '\0';
            substituer(entete);                       /* for f in $(ls) */
            char *mots[64];
            int n = 0;
            char *mot = strtok(entete, " ");
            while (mot != NULL && n < 63) {
                mots[n++] = mot;
                mot = strtok(NULL, " ");
            }
            mots[n] = NULL;
            if (n < 3 || strcmp(mots[2], "in") != 0) {
                printf("Erreur de script ligne %d : for VAR in ...\n", i + 1);
                return 0;
            }
            remplacer_variables(mots + 3);               /* for x in $HOME ... */
            for (int k = 3; k < n; k++) {
                setenv(mots[1], mots[k], 1);          /* VAR prend la valeur suivante */
                if (executer_bloc(lignes, i + 2, pos_done)) return 1;
            }
            i = pos_done + 1;
            continue;
        }

        /* ---- une commande normale ---- */
        if (executer_ligne(l)) return 1;
        i++;
    }
    return 0;
}

/* Lit un fichier (script ou ~/.ocshrc) et exécute ses lignes.
 * Renvoie 1 si quit, 0 sinon, -1 si le fichier n'existe pas. */
int executer_fichier(const char *chemin) {
    FILE *f = fopen(chemin, "r");
    if (f == NULL) {
        return -1;
    }
    static char texte[1000][TAILLE];         /* static : trop grand pour la pile */
    char *lignes[1000];
    int nb = 0;
    while (nb < 1000 && fgets(texte[nb], TAILLE, f) != NULL) {
        lignes[nb] = nettoyer(texte[nb]);
        nb++;
    }
    fclose(f);
    int quitter = executer_bloc(lignes, 0, nb);
    remettre_ecran();
    return quitter;
}

/* ======================================================================
 * PROGRAMME PRINCIPAL
 * ====================================================================== */
int main(int argc, char *argv[]) {
    char ligne[TAILLE];             /* buffer : la commande tapée par l'utilisateur */

    /* ===== SIGNAUX ===== */
    signal(SIGINT, SIG_IGN);        /* Ctrl+C : ocsh l'IGNORE, il ne meurt pas */

    struct sigaction sa;            /* SIGCHLD : un enfant est terminé */
    sa.sa_handler = gerer_sigchld;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;       /* fgets et waitpid ne sont pas interrompus */
    sigaction(SIGCHLD, &sa, NULL);

    /* ===== MODE SCRIPT (Jalon 6) : ./ocsh script.ocsh ===== */
    if (argc > 1) {
        if (executer_fichier(argv[1]) < 0) {
            printf("ocsh : impossible d'ouvrir %s\n", argv[1]);
            return 1;
        }
        return dernier_code;
    }

    /* ===== FICHIER ~/.ocshrc (Jalon 5) : lu au démarrage ===== */
    char *home = getenv("HOME");
    if (home != NULL) {
        char rc[TAILLE];
        snprintf(rc, TAILLE, "%s/.ocshrc", home);
        if (executer_fichier(rc) == 1) {
            return 0;
        }
    }

    /* ===== BOUCLE INTERACTIVE (REPL) ===== */
    while (1) {
        remettre_ecran();                         /* écran normal pour le prompt */

        printf("ocsh> ");                         /* Read : afficher le prompt */
        fflush(stdout);

        if (fgets(ligne, TAILLE, stdin) == NULL) {    /* Ctrl+D = EOF */
            printf("\nAu revoir !\n");
            break;
        }

        if (executer_ligne(ligne)) {              /* Eval : exécuter la ligne */
            printf("Au revoir !\n");             /* quit */
            break;
        }
    }                                             /* Loop : recommencer */

    return 0;
}
