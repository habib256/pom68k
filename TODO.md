# TODO — feuille de route

Ce fichier contient uniquement du travail ouvert. Les résultats, mesures,
fausses pistes et décisions terminées vivent dans `CHANGELOG.md` et
`CHANGELOG_INDEX.md`. Les détails d'implémentation vivent dans `DEV.md`,
`src/jit/POM68K_JIT.md`, `docs/JIT_BRINGUP.md` et les notes vendor.

`STATUS.md` est généré depuis les manifests CMake et reste la source de vérité
pour les gates. Toute tâche fermée quitte ce fichier dans le même changement
qui ajoute son entrée au `CHANGELOG`. Une tâche dit ce qui **reste** : ce qui
a été tranché en chemin part au `CHANGELOG`, la tâche n'en garde qu'un
pointeur.

**Un renvoi extérieur cite le NOM d'une section, jamais son numéro** — écrire
`TODO.md § Services réseau`, abrégeable à son premier mot quand la place
manque (`§ Objectif`, `§ Phase 1`, `§ Phase 2`, `§ Vitesse`, `§ Preuve`,
`§ Services`, `§ Fidélité`, `§ Nouvelles machines`, `§ En sommeil`,
`§ Recherche`, `§ NeoST`). Une sous-section se cite `§ Phase 1 › Socle`,
`› Boucle amont`, `› Couverture`, `› Défauts`, `› Listes`,
`› Justesse 68030`, `› Justesse 68040`, `› Temps`, `› Interprète`,
`› Surface`, `§ Phase 2 › JIT justesse`, `› JIT performance`. Les renvois
antérieurs à la réorganisation du 2026-11-24, `§ Moteur › <sous-section>`,
désignent la sous-section de même nom, rangée désormais dans l'une des deux
phases (`› Convergence` : dans § NeoST). Les numéros bougent à chaque
réorganisation.

## Objectif principal — la Moira de Dirk pour tous les Macintosh 68k, puis le JIT

**Le but.** Améliorer la Moira de Dirk Hoffmann — d'abord en correctifs de
notre file (`extern/moira/patches/`), puis en pull requests chez lui —
jusqu'à ce que son cœur émule parfaitement toutes les ROM des Macintosh 68k
et tous les Mac OS 68k (décision du propriétaire, 2026-11-24). Un défaut
trouvé sur un Mac qui est un comportement du processeur va dans son cœur ;
seul ce qui est propre au Macintosh reste dans la couche de POM68K
(`src/MoiraCompat.h`, les wrappers CPU).

**Une branche, un commit de référence.** `0139930a` fige l'ancien POM68K :
le fork NeoST de Moira et le JIT actif, tels qu'avant la bascule
(`1689ebe7`). C'est un ancêtre de `main`, et son code est celui de la
release source `moira-pom68k-20261122-228e63a5` (trois commits de
documentation et d'outils plus tard) ; la branche `main_old` qui le nommait
a été supprimée le 2026-12-03. Il sert de référence pour comparer un
comportement et de source pour reconstruire le JIT. `main` est
la nouvelle référence : la Moira de Dirk (`master`, commit dans
`extern/moira/patches/BASE`, branche FPU fusionnée) plus la file de
correctifs (`extern/moira/POM68K_VENDOR.md` § Inventory of local patches),
interpréteur seul jusqu'au 2026-12-10 ; depuis, `POM68K_JIT=ON` par défaut et
le 68040 sur `direct040` (les gates JIT admis s'enregistrent). Bascule et
état de départ : `CHANGELOG` 2026-11-24 (`2026-11-24-dirk-moira-base`).

**Deux phases, dans l'ordre** (décision du propriétaire, 2026-11-23/24) :

1. **§ Phase 1 — Valider l'interpréteur** jusqu'à ce que tout soit vert, au
   sens du critère de sortie écrit en tête de la phase (règles de
   `CLAUDE.md` § Validating the interpreter). En cours.
2. **§ Phase 2 — Reconstruire le JIT** sur ce cœur, petit à petit à partir
   du code de `0139930a` : fonctionnel d'abord, rapide ensuite, chaque étape
   admise par ses propres gates (`src/jit/POM68K_JIT.md`).

Tout le reste (jalons produit, vitesse hors CPU, NeoST, dépôt) est après les
deux phases, hors du chemin principal.

**Reprendre ici (état au 2027-01-01, sur le M4 ; avant, 2026-12-23 sur l'hôte x86-64).**
Le 2027-01-01 (`CHANGELOG.md` 2027-01-01) : sur AArch64, une suite a une
copie rapide (registres et drapeaux dans ceux de l'hôte), les instructions
auxiliaires et les décalages sont émis, les cas rares du 68030 sont des
routines partagées : 7,8 à 18 fois l'interpréteur sur sept programmes de
calcul, 4,4 et 5,1 en virgule flottante. Les quatre pièces sont aussi dans
l'émetteur x86-64 (`CHANGELOG.md` 2027-01-01 (second)) : 4,9 à 26 fois
l'interpréteur sur les hôtes Linux et Windows de la CI (2027-01-01 (third)).
Suite : (a) cet émetteur **sous ASan/UBSan**, et ses locksteps avec ROM **sur
un vrai hôte x86-64** ; (b) la virgule flottante, dont l'opérande mémoire et les gardes
passent par C++.
Le 2026-12-25 (`CHANGELOG.md` 2026-12-25) : JIT 68030 ouvert, étape S6a
faite (chemin mémoire, correctif 25 : −34 % et −37 % sur `jit_bench_lcii`
sous l'interpréteur). S6b version 1 faite (`CHANGELOG.md`
2026-12-25 (third)) : `native030` compile sur AArch64 les instructions sur
registres et les branchements du 68030, sur demande seulement : −6,5 % et
−7,3 % sur `jit_bench_lcii`. Version 2a faite le 2026-12-26
(`CHANGELOG.md` 2026-12-26) : les lectures mémoire vers un registre, −18,1 %
et −20,3 %. Version 2b faite le 2026-12-27 (`CHANGELOG.md` 2026-12-27) :
les écritures, MOVEM, BSR, JSR, JMP et RTS, −30,4 % et −36,9 %, 90,6 % des
instructions du banc en code natif. Le 2026-12-28 (`CHANGELOG.md` 2026-12-27
(second), 2026-12-28) : toutes les cartes 68030, cache de données coupé, page
absente de l'ATC, enchaînement des suites sur AArch64 ; `native030` est le
choix d'`auto` sur AArch64 (−15 à −47 % sur neuf cartes), et `native040` y
enchaîne ses suites (−4 %). Le 2026-12-29 (`CHANGELOG.md` 2026-12-29
(second)) : l'enchaînement est dans l'émetteur x86-64, les écritures de SR,
les opérations sur bits et immédiats en mémoire et les traps A-line sont dans
les suites (LC II −38 %, Quadra 605 −17 % depuis le matin), et le paquet
macOS Universal a les backends natifs. Le 2026-12-30 (`CHANGELOG.md`
2026-12-30 (third)) : la virgule flottante est dans les suites, `native030`
est le choix d'`auto` sur x86-64 et Windows x86-64 a les deux backends,
mesurés sur la CI (`compute-bench.yml`). Suite : (1) **sur un vrai hôte
x86-64, puis sur un hôte Windows**, les locksteps avec ROM (verts sous
Rosetta, conventions Win64 comprises) ; (2) la IIfx garde un lot fixe de 64 cycles et ne gagne presque rien :
donner aux firmwares de ses deux IOP une annonce de leur prochaine écriture
visible, comme `M740::reach()` (`CHANGELOG.md` 2026-12-30, qui a fait
toutes les autres cartes : −19 à −73 % sur onze bancs). Aucun gate ne tient
les conditions `dataCycle.completed` et `fcSource` de `pomNative030Ready()`.
Le 2026-12-24 (`CHANGELOG.md` 2026-12-24) : la jambe AArch64 due est faite
et verte (locksteps et palier `m040` sous `native040`, palier
`m040|m030|etalon|jit` en release sur `0d6a8ae6`) ; puis la charge
compacte, les cycles comptés et la sonde hors ligne portés dans l'émetteur
A64 (`CHANGELOG.md` 2026-12-24 (second) : `native040` −15,6 % et −10,0 %
sur le M4).
Le 2026-12-23 (`CHANGELOG.md` 2026-12-23 (release), (second), (third)) :
release 0.3.6 publiée (tag sur `0a2636ba`) ; harnais de fuzz borné par les
pages écrites ; queues partagées de `native040`, `CodeGuard::live`, purge
différée et gate `tinybuf`.
Le 2026-12-22 (`CHANGELOG.md` 2026-12-22) : densité du code émis par
`native040` sur x86-64 et table de pages devant `pomDirectProbe()` ; la
suite est dans « JIT : suite de S4 » ci-dessous (« fait le 2026-12-22 »).
Le 2026-12-18 sur l'hôte x86-64 (`CHANGELOG.md` 2026-12-18 (fourth) à
(sixth)) : palier de release `m040|m030|etalon|jit` sur `cdf25d22`, aucun
rouge ; `native040` porté sur x86-64 (machinerie commune, un émetteur par
hôte), paliers `m040` sous `native040` 114/114 ; trois fonctions du pas
direct forcées en ligne sous GCC (−4,1 % pour `direct040`). L'émetteur
AArch64 est qualifié sur le M4 depuis le 2026-12-24.
La base de Moira est `990e3d5` depuis le 2026-12-15 (`CHANGELOG.md`
2026-12-15) avec 23 correctifs locaux : Dirk a fusionné cinq PR 68030 du
fork du propriétaire (#63-#67 : temps de CMP/CMPA, de JSR/BSR/RTS et de
MOVEP, registres TT avec TC.E à zéro, écriture partielle qui manque le
cache de données). La #65 remplace l'ancien correctif 18 ; les correctifs
19-24 sont devenus 18-23, et les numéros des paragraphes datés ci-dessous
sont ceux de leur jour. Palier machines x86-64 sur cette base
(2026-12-16, 469 gates) : 466 verts, aucun verdict 68040 changé.
Trois gates 68030 rouges à un instant d'échantillonnage déplacé par les
nouveaux temps, rejoués verts une fois leurs sondes corrigées (la sonde
vidéo externe du 180c relit la liste des écrans, `iifx_persist_etalon`
attend l'article « Nouveau dossier » du Finder ; `CHANGELOG.md` 2026-12-15
et 2026-12-16).
`iifx_persist_etalon` : cause établie le 2026-12-16 (l'article « Nouveau
dossier » du Finder est désactivé quelques ticks après l'affichage du
bureau, l'ancien cœur échoue de même 5 images plus tard) ; la gate attend
l'article, le second geste est retiré (`CHANGELOG.md` 2026-12-16). Restent
[F] : pourquoi le Finder ne réajuste pas ses menus avant `_MenuKey`, et
laquelle des #63-#67 déplace l'instant de 5 ticks (aucune bissection).
Palier `m040|m030|etalon|jit` en configuration de release sur `a758f486`
(x86-64, 2026-12-16, 470 gates, `build/tier-runs/20261216-073024-a758f486`) :
**interrompu par l'arrêt de l'hôte à 462 gates finies, toutes vertes**
(13 désactivées à part), donc non enregistré dans `STATUS.md`. Toutes les
gates `jit` et les gates des Duo y sont passées. N'ont pas tourné dans ce
palier : `sonora_persist_etalon`, `centris_persist_etalon`,
`q605_persist_etalon`, `q630_persist_etalon`, `q700_persist_etalon`,
`lcii_persist_etalon`, `q700_soak_etalon`, `lcii_floppy_etalon` (les six
`persist` sont vertes dans le rejeu sans LTO du même jour, sur l'arbre
suivant). Rejoué sur AArch64 le 2026-12-16 au soir, en configuration de
release : 472 gates finies sur `be3518c5` (fusion de `jit/open-items`),
seul `docs_test` rouge pour le registre (`STATUS.md`, `CHANGELOG.md`
2026-12-16 (evening)), puis sur `09cd8a0d` (Duo 280 et `runMoveMM`) :
473 gates finies, seul `docs_test` rouge pour le registre, 485
verdicts égaux à ceux de `be3518c5` (`run_tier.py diff`), le boot du Duo 280
de 40 s à 17 s dans le palier même ; la tête `1e6d97fb` rejouée sur
les 62 gates qu'elle touche, vertes. Jambe x86-64 sous Rosetta le 2026-12-17
(`build-x64-proof`, sans LTO) : `unit|jit` 282 verts, `m040` 112 verts
(`STATUS.md`). Le même palier en configuration de release sur le vrai
hôte x86-64, sur `cdf25d22` (2026-12-18, `build/tier-runs/20261218-155047-cdf25d22`) :
475 gates finies, 480 exécutées, aucun rouge, 8 sauts faute des images
`.moof` et 1,44 Mo dans `disks35/` sur cet hôte ; contre le palier du
2026-12-16 (`7701c1ef`), 479 verdicts égaux, les 3 rouges d'alors verts
(`CHANGELOG.md` 2026-12-18 (fourth)).
Avant cela la base était `8668f3d` (2026-12-09, `CHANGELOG.md` 2026-12-09
(second)) avec 22 correctifs locaux (le 22, indice ATC du 68030, accordé et
ajouté le 2026-12-10 : `CHANGELOG.md` 2026-12-10 ; palier `m030` vert). Dirk y a fusionné les PR #62 (accès
mal aligné à cheval sur deux pages, remplace l'ancien correctif 15 ; les
correctifs 16-21 sont devenus 15-20) et #61 (une écriture 68040 refusée par
la MMU attend en tampon de write-back, l'instruction se termine ; format de
sauvegarde v45). Le correctif 21, nouveau, fait redémarrer MOVEM (MC68040UM
§8.4.6.2 CM, décision du propriétaire du 2026-12-09) ; BFSET, le push de JSR
et MOVEP suivent #61. Vérifié sur le M4 : `asset-none` et les gates CPU ;
palier machines `m040|m030|etalon` vert sur AArch64 (376/376, 1 saut sans
disque pressé), fusionné et poussé le 2026-12-09 ; jambe x86-64 verte sous
Rosetta (`build-x64-proof`, 4e479113, 376/376, 375 exécutés, même saut ;
`STATUS.md`), à rejouer sur le vrai hôte x86-64 à son prochain passage. Les ATC 68040 sont 16
ensembles de 4 voies avec un compteur de remplacement par ATC
(`CHANGELOG.md` 2026-12-08). Dirk avait fusionné la PR #60 le 2026-12-05 :
elle remplace l'ancien correctif 21 et fait terminer par RTE l'instruction
reprise sur le 68030. Faits le
2026-12-03 (`CHANGELOG.md`, entrées de ce jour) : sauvegardes par son
`Moira::serialize()` (format v43), CIIN par carte et carte MMU mesurée au
Finder, /CDIS sur les cartes GLUE (correctif 17), délégué STERM/CBACK
(correctif 18) avec la réponse de bus par adresse dans chaque `*Memory`
(étape neutre), registres TT du 68030 (correctifs 19 et 20). La branche
`main_old` est supprimée (`0139930a` la remplace partout). Les deux
architectures ont leur verdict `STABLE` sur `67f8bdcd` (375 verdicts égaux,
374 exécutés ; `CHANGELOG.md` 2026-12-04). Règle du propriétaire
(2026-12-04) : plus de palier lancé pour le seul verdict, chaque étape joue
son palier complet et se compare au précédent par `run_tier.py diff`
(`DEV.md` § 6). Dans l'ordre :

1. **Mesures en attente.** (a) À décider par le propriétaire : exclure
   `build/` et `hdv/work/` de Time Machine (`tools/run_tier.py host` les
   nomme). (b) La mesure de vitesse AArch64 sur hôte au repos — celle du
   2026-11-29 est provisoire (`HOST BUSY`). (c) L'empreinte de `jit_bench`
   (Quadra 605) diffère entre les hôtes — le SHA-256 de
   `hdv/MacOS-8.1-boot.vhd` sur l'hôte x86-64 réel est `3902f37e…`
   (mesuré le 2026-12-08), différent du `b0553e21…` du M4 : les deux
   hôtes n'ont pas la même image, à aligner avant de comparer les
   empreintes (`CHANGELOG.md` 2026-11-29, second). (d) Les quatre planchers de
   `sst68030_solo` relevés le 2026-12-03 à 189, 219, 265, 275 : le commit
   qui apporte le gain n'est pas identifié. Recette d'un palier :
   `cmake --build build --parallel 4`, `asset-none`, `moira_queue.py
   check`, `tools/run_tier.py start -L 'm040|m030|etalon' -j3`, puis
   `tools/run_tier.py record` (`DEV.md` § 6) ; sous Rosetta,
   `--build-dir build-x64-proof` et `--no-build`.
2. L'adaptateur Musashi de Dirk (`Adapters/Musashi` depuis son `7813c92`,
   `MOIRA_VIRTUAL_API=false`) ne définit pas les délégués des correctifs 5
   (`didReachWatchpoint` avec le type d'accès) et 17 (`sterm`) : ses cibles
   `callbacksmoira` et `sim` ne lient pas avec la file (vérifié le
   2026-12-08 sur `6fe8598`). À régler si l'un de ces correctifs part en PR.
3. [F] Position de la lecture supplémentaire de `MOVEM.L <ea>,liste` sur
   68000 : le cœur la fait à l'adresse de l'opérande avant les registres,
   SingleStepTests et MAME après le dernier ; le manuel ne fixe que le
   nombre. À trancher par une capture de bus sur 68000.
4. **JIT : suite de S4.** S2c, S4a et S4b faites le 2026-12-10
   (`CHANGELOG.md` 2026-12-10, (second) à (sixth)) : correctif 22
   (−8,6 % sur `jit_bench_lcii`) ; `threaded` plus lent que
   l'interpréteur, donc aucune `autoFamilies` (S3) ; `direct040` dans la
   boucle de fenêtre du moteur avec le correctif 23, accès de données,
   modes absolus et relatifs au PC, MOVE mémoire-mémoire, lecture-
   modification-écriture, JSR/PEA/LEA, MOVEM, modes indexés, mémo de
   traduction : −14,8 % contre l'interpréteur en ABBA sur 6 000 trames du
   Quadra 605, et choix d'`auto` sur le 68040. Correctif 24 (double faute
   de bus sur une pile d'erreur d'adresse). Reste :
   JIT actif par défaut là où il gagne et est stable (décision du
   propriétaire du 2026-12-10 : la règle Q1 tombe dès qu'un gain est mesuré) ;
   accélérer encore `direct040` (fait le 2026-12-11 : lectures de
   périphérique par `read()` de Moira, changements de flot hors fenêtre,
   formes simples ; reste JSR/JMP/PEA aux modes qu'aucun gate n'exécute et
   les écritures de périphérique), puis le générateur natif AArch64. Plan
   de (b), étape S5 (inventaire champ par champ des 45 champs que lit le
   générateur A64 : `extern/moira/POM68K_VENDOR.md` § The A64 generator's
   layout) : une table de déplacements calculée à l'exécution
   dans `CpuSeam` (adresse d'un membre moins adresse de l'objet, pas
   d'`offsetof` sur une classe non standard) remplace `PomJitLayout` ; les
   chemins du cache 68040 et de l'ATC du fork disparaissent ; le contrat par
   instruction (fetch de fenêtre avec pas d'ATC et pénalité de port étroit,
   échantillonnage IPL, `syncCyclePenalty`) est reproduit dans le code
   généré, la synchronisation pouvant être regroupée jusqu'à la prochaine
   échéance périphérique (`Engine::setPeriphDeadline`), en rejouant
   l'arithmétique de `syncCyclePenalty` (`budget.accumulated`,
   `budget.stalled`) et à condition que le wrapper dise qu'aucune prise
   (`onSyncCharge`, `onPeriphCatchUp`) n'est active ; le même regroupement
   servirait `direct040` (fait le 2026-12-11 pour `direct040`, −5,9 %). Locksteps et fuzzers avant toute `autoFamilies`.
   La perte de `direct040` sous LTO (−11 % au lieu de −23 % contre
   l'interpréteur) est contournée : ses trois unités sont compilées sans LTO
   (−18,5 %, 2026-12-11 (fourth)) ; la cause reste à comprendre. Un mémo de la page hôte des accès (−1,9 %) attend
   un gate qui change la réponse de `dataSpan()` sous une page déjà en mémo. `JSR`/`PEA`
   indexés (aucun gate n'en mesure le coût) ; le rejeu sur le vrai hôte
   x86-64 est fait le 2026-12-16 (configuration de release, ABBA ×3 sur
   3 000 trames : interpréteur 10,68 s, `direct040` 9,30 s, −12,9 %,
   empreintes égales ; `CHANGELOG.md` 2026-12-15). Le profil du même jour
   mettait le temps dans le coût fixe d'un pas et d'un accès sondé, pas
   dans les instructions rendues à Moira ; le 2026-12-16 le pas choisit son
   gestionnaire au décodage, la fenêtre de fetch est testée une fois par
   instruction et la sonde mémorise la plage hôte de la carte par page :
   `direct040` 7,39-7,47 s contre 9,15-9,37 s, soit 27 % plus vite que
   l'interpréteur sur l'hôte x86-64 (`CHANGELOG.md` 2026-12-16 ; à rejouer
   sur le M4). Refusé, mesuré plus lent : des instances de `runLoad` par
   forme (branche `jit/step`). Ouverts par ce travail :
   - fait le 2026-12-16 au soir (`CHANGELOG.md` 2026-12-16 (evening) et
     (night)) : la branche `jit/open-items` est fusionnée après son palier
     de release sur le M4 ; `direct040` y est 6,4 % plus rapide (−32 à
     −34 % contre l'interpréteur sur le M4, hôte au repos). Le Duo 280 arme
     la fenêtre de fetch (il ne l'ouvrait jamais : `direct040` n'y
     exécutait rien, le JIT par défaut y était plus lent que
     l'interpréteur) et l'échéance périphérique de `Moira040Cpu` : boot au
     Finder 15,7 s au lieu de 40 s. Son premier lockstep a trouvé un défaut
     de `runMoveMM` (destination prouvée avant une source qui rate l'ATC et
     peut évincer son entrée), corrigé, tenu aussi sans asset
     (`jit_program_fuzz_040_atcset_test`). Les locksteps de carte des
     Quadra ne l'avaient jamais rencontré parce qu'avec leurs points de
     contrôle fixes de 50 cycles leurs 2 000 000 de pas s'arrêtent à
     ~394 M cycles ; sous gigue le Quadra 700 échoue aussi sur l'ancien
     code et a sa gate (`CHANGELOG.md` 2026-12-17 (later)). Les neuf autres
     locksteps de carte (Centris 650 sous `direct040`, les 68030 sous
     `threaded`) passés sous la même gigue le 2026-12-17 sur le M4 :
     tous identiques (2,4 G cycles, 0,6 G pour la SE/30 et la IIfx) ; non
     enregistrés ;
   - fait le 2026-12-17 (accord du propriétaire, `CHANGELOG.md`
     2026-12-17 (evening)) : le correctif de file 24, « époque de données »
     de `MMU040` (`depoch`, bougée par TC, DTT0/1, chaque insertion dans
     l'ATC de données, les vidages, le reset et un état restauré), réduit la
     validation du mémo de `pomDirectProbe` à trois comparaisons : −3,0 %
     sur `jit_bench` (Quadra 605, release, M4) ;
   - la couverture n'est plus le levier : sur `jit_bench` (Quadra 605,
     3 000 trames, M4, 2026-12-17) `direct040` décline 1,65 M
     instructions sur 305,7 M (0,5 %), mesuré par un histogramme local des
     seules instructions déclinées. Le temps restant est le coût fixe du pas,
     ce qui va dans le sens du générateur natif (S5) ;
   - `pomDirectDataCycle()` et `pomDirectEnd()` : intégrées dans le
     binaire de release AArch64 (`94945bcf`, `nm` : aucun symbole) ; seuls
     `pomDirectPrefetch()` et `pomDirectPrefetchPoll()` restent hors ligne,
     un site d'appel chacun. Sur x86-64 (GCC 15, `POM68K` de release sur
     `cdf25d22`, `objdump`) : `pomDirectEnd()` (17 sites d'appel),
     `pomDirectPrefetchPoll()` (17) et `pomDirectDataCycle()` (2) restent
     hors ligne dans les gestionnaires de `direct040` ; forcées sous GCC
     (`POM_SEAM_INLINE`) le 2026-12-18 : −4,1 % pour `direct040` sur
     `jit_bench` (`CHANGELOG.md` 2026-12-18 (sixth)).
   - S5 commencée le 2026-12-17 (`CHANGELOG.md` 2026-12-17 (night)) :
     `native040` (AArch64 ; x86-64 depuis le 2026-12-18 (fifth)) compile en code hôte les suites
     d'instructions que `direct040` exécute (registres, opérandes en
     mémoire aux modes (An), (An)+, -(An), (d16,An), abs.W/L, lecture-
     modification-écriture, Bcc qui continue, boucle sur son début), avec
     le contrat de frontière de `direct040` instruction par instruction.
     Le 2026-12-18 (`CHANGELOG.md` 2026-12-18, (later), (third)) : suites
     gardées pour la vie du tampon, TLB de données lu en ligne, MOVE
     mémoire-mémoire, MOVEM, LEA, (d8,An,Xn), BSR/JSR/RTS/JMP, PEA,
     LINK/UNLK, BRA suivi, sorties réduites à un enregistrement (code ÷ 3,6) ;
     `direct040` gagne décalages et rotations sur Dn, ADDA/SUBA/CMPA #imm,
     BSR.L, JMP par registre, BFxxx sur Dn. Mesuré au calme (release, M4,
     ABBA ×3, empreintes égales à celle de l'interpréteur) : −62,5 % contre
     `direct040` sur 3 000 trames (−74,7 % contre l'interpréteur), −36,5 %
     sur 8 000 (−51,7 %). Paliers `m040` de release 114/114 sous `native040`
     et sous le défaut. Pas encore le choix d'`auto` (`autoFamilies` vide) :
     décision du propriétaire. Reste : JSR/JMP
     indexés, MOVE.L (d16,PC),-(SP), ORI/MOVE vers SR, MOVE SR,-(SP), CMPM,
     BCLR #n mémoire (gabarits du fuzzer à la clé) ; le coût d'entrée d'une
     suite. Recensement du 2026-12-19 et mesures du 2026-12-20
     (`CHANGELOG.md` 2026-12-19 (second), 2026-12-20, hôte x86-64) sur les
     trames 3 000-8 000 du banc : la couverture (87 % des instructions dans
     les suites) et le tampon de code ne sont pas le levier ; l'ATC de
     données qui se renouvelle non plus (un vidage du TLB des suites pour
     39 entrées, ≈ 2 % du temps). Le temps est dans les sorties : 41,4 M
     branches prises qui quittent la suite, 28,3 M fins de suite, 16,5 M
     refus dont 9,7 M RTS vers une adresse hors de la fenêtre de fetch.
     Faits : un recul exponentiel sur les suites qui ne retirent rien (gain
     non établi), MULU.W/MULS.W, le format complet 68020 des modes indexés,
     le JSR mémoire-indirect et MOVE #imm vers -(An)/(d16,An) dans
     `direct040`, la clé du TLB testée en place à l'entrée d'une suite
     (−3,6 % à 3 000 trames). Mesuré neutre et non fusionné : un chaînage par
     une fonction C++ à chaque sortie (branche locale `jit/chain`, miroir
     A64 jamais exécuté) — la sortie et la validation du successeur
     coûtent, pas le retour. Leviers restants, tous dans les deux
     émetteurs : une sortie qui pose ses constantes en ligne et teste un
     lien en ligne (vrai chaînage) ; un RTS/JSR/JMP hors fenêtre terminé
     par la sortie avec le préchargement complet du CPU. [F] des gates :
     retirer `gen`, `dtlb`, `super` ou `open` de la clé du TLB, un à la
     fois, passe tous les jeux ; `readBuffer` de MOVE #imm,(d16,An) n'est
     vu par aucun. Le
     générateur x86-64 est fait le 2026-12-18 (`CHANGELOG.md` 2026-12-18
     (fifth)) : la machinerie des suites est commune
     (`JitBackendNative040.inl`), un émetteur par hôte ; l'émetteur AArch64
     y a été déplacé sans changement ; ses jeux de fuzz sont verts dans la
     nightly aarch64 du 2026-12-19, ses locksteps et le palier `m040`
     sur le M4 le 2026-12-24.
     Sur l'hôte x86-64 : −66,1 % contre `direct040` sur 3 000 trames,
     −38,0 % sur 8 000 (release, empreintes de l'interpréteur) ; palier
     `m040` sous `native040` 114/114 (build sans LTO, puis en release sur
     `ba1bfcad`). La charge bloquée d'une suite
     (`chargeSlow()`, branche « stalled » de `pomDirectCharge()`), qu'aucun
     programme 68040 n'atteint seul (aucune charge sous 2 cycles), est
     exercée depuis le 2026-12-19 par `jit_program_fuzz --debt` (une dette
     de cycles posée aux frontières de tranche ; deux gates, `direct040` et
     `native040` ; `CHANGELOG.md` 2026-12-19).
   - fait le 2026-12-22 sur l'hôte x86-64 (`CHANGELOG.md` 2026-12-22) :
     les trames tardives de `native040` perdent au cache d'instructions,
     pas aux entrées de suite (profil callgrind avec simulation de cache :
     2,3 Ko de code par suite, un défaut de premier niveau toutes les
     23 instructions ; le `memcmp` d'entrée, le chaînage et l'ordre de
     l'index mesurés sans effet). L'émetteur x86-64 émet des suites 40 %
     plus petites pour le même contrat : charge en trois instructions (horloge +
     `budget.accumulated` dans un registre contre une limite, l'entrée en
     dette passant par `pomNativeChargeDebt()`), cycles de données comptés
     pour la sortie (`PostRec::cumD`), registre de base biaisé, sonde hors
     ligne après les stubs. `pomDirectProbe()` répond d'abord par une table
     des pages acceptées : le gain est celui de `direct040`.
   - fait le 2026-12-23 sur l'hôte x86-64 (`CHANGELOG.md` 2026-12-23
     (third)) : prologue et queues de sortie de `native040` émis une fois
     par tampon et partagés (`commons()`, x86-64) ; le garde d'écriture
     sait qu'il ne garde rien (`CodeGuard::live`) ; une purge demandée
     sous une suite est différée à son retour ; la purge sur tampon plein
     a son gate (`jit_program_fuzz_040_native040_tinybuf_test`). Release,
     contre le `jit_bench` du 2026-12-22 (sources de la 0.3.6) : `direct040` −5,1 % et −3,9 %, `native040` −2,3 % et
     −3,3 % (3 000 et 8 000 trames). Restent, par
     rendement attendu : un seul TLB de données
     pour la sonde et les suites ; le pas de `direct040` (≈ 280
     instructions hôte par instruction 68k dans le moteur, `runLoad` en
     tête) ; prologue et queues partagés dans l'émetteur A64, gain non
     mesuré. `native040` est le choix de `auto` depuis le 2026-12-25.
     La moitié
     « après le retour » de la purge différée n'a pas de mutation rouge en
     build de release (un passage ASan propre, qui n'est pas un gate).
     Ouvert dans la preuve (`CHANGELOG.md` 2026-12-23 (release) et
     (second)) : huit lignes AArch64 de `STATUS.md` du 2026-12-10 au
     2026-12-16 comptent encore 13 gates désactivées comme exécutées (leurs
     logs sont sur le M4) ; la comparaison
     entière de `jit_program_fuzz` ne reste que sous Windows, où aucun job
     ne la compile ; les
     autres sauts de l'arbre sortent toujours en code 0 (environ 188
     sites ; `dir2hfs_selftest` et les trois `gui_*smoke_test` sortent en
     77).
   Reste aussi la divergence de `MMU040::setTC`, qui
   vide l'ATC alors que MC68040UM § 3.7.4 dit le contraire (consignée, rien
   envoyé à Dirk pour l'instant). Historique de l'étape
   (S0, S1, S2a et S2b sont faites ; S0,
   l'inventaire de la couture, est dans `extern/moira/POM68K_VENDOR.md`
   § The JIT seam on Dirk's core). Décisions du propriétaire du
   2026-12-04 sur les questions du plan `scratchpad/2026-11-25/JIT_PLAN.md` :
   Q1 le 68030 reste d'abord sur l'interpréteur ; Q2 toutes les accroches
   du cœur vivent dans notre file, rien n'est demandé à Dirk pour le JIT ;
   Q3 le 68040 d'abord ; Q4 les sauvegardes restent indépendantes du
   moteur (aucun état JIT sérialisé) ; Q5 AArch64 premier backend natif,
   x86-64 second ; Q6 `POM68K_JIT` reste OFF par défaut (remplacée le 2026-12-10 : ON
   là où il gagne et est stable) ; Q7 pas de
   fenêtre de données ni de thunk d'accès exact au début ; Q8 sans objet.
   S2b (2026-12-09, branche `jit/s2b`, `CHANGELOG.md` 2026-12-09) : le
   correctif 21 de la file, accordé le 2026-12-08, sert les mots
   d'instruction du 68040 depuis la mémoire hôte ; −44 % sur `jit_bench`
   (Quadra 605) sous l'interpréteur comme sous `threaded`. Paliers joués le 2026-12-09 sur l'hôte x86-64 (`STATUS.md`) :
   interprété 376 gates verts, verdicts égaux à ceux du palier du rebase
   (24 gates sautés faute de liens d'assets dans le worktree, rejoués
   seuls : 24 exécutés, verts) ; sous `POM68K_CPU_ENGINE=jit` 406 gates
   verts, 398 exécutés. Ouvert : dans un build `-DPOM68K_JIT=ON`,
   `gui_smoke_test` est rouge (le changement de moteur est refusé pour
   le 68000) ; non rejoué sur l'arbre d'avant S2b. Jambe AArch64 de S2b
   verte le 2026-12-10 (`build-jit/tier-runs/20261210-021301-2b6a2383`,
   406 gates, 405 exécutés, 1 saut sans disque pressé ; `run_tier.py diff`
   contre le palier interprété `build/tier-runs/20261209-174128-f6dcbc55` :
   376 verdicts égaux, 0 changé, temps médian ×1,06, hôte chargé) ;
   `gui_smoke_test` y est aussi rouge. Les enregistrements x86-64 des deux paliers S2b sont sur
   l'hôte x86-64, dans `build/tier-runs/` (`20261209-031329-2ca29dd7`
   interprété, `20261209-074817-2ca29dd7-jit`), base du prochain
   `run_tier.py diff`. Ensuite : S2c (profiler le 68030 d'abord) ou S3
   (`threaded` admis, blocs sur la fenêtre du cœur, sonde ATC seule).
5. **Suite de la PR #61 chez Dirk.** Le correctif 20 (MOVEM redémarre,
   MC68040UM §8.4.6.2, §8.4.6.7) est à proposer en PR ; elle doit modifier
   ses sous-cas « Two faulted writes » et « Three faulted writes »
   (`Tests/Unit/MmuExecTests.cpp`), qui terminent MOVEM avec des
   write-backs. Le propriétaire lit le texte exact avant tout envoi. [F] :
   BFSET/BFCHG, le push de JSR et MOVEP suivent #61 alors que WinUAE les
   redémarre (une écriture qui n'est pas la dernière de l'instruction) ; le
   manuel ne dit rien, une capture sur un vrai 68040 tranchera
   (`moira_rules_test` `nonLastStoreFollowsPr61_040`,
   `movepFaultRestarts040`).
6. En parallèle, sans bloquer : le seul point encore ouvert de la note de
   passation `scratchpad/2026-11-25/HANDOVER.md` est la limite FCL [F]
   (§ Phase 1 › Boucle amont, « Mesurer sur un vrai 68030 ») ; les autres
   sont faits (adresse de faute 68040 : correctif 11, PR #53 ; FMOVE vers la
   mémoire du 6888x : correctif 14 ; banc PTEST : `e8d8bd03`).

---

## Phase 1 — Valider l'interpréteur

**Sortie — « tout est vert », concrètement :**

1. **Le cœur de Dirk, avec des correctifs proposables chez lui, démarre
   chaque ROM du catalogue** (`kMachineProfiles`, `src/MachineCatalog.h`)
   **et chaque logiciel système pour lequel POM68K a un gate**, par un gate
   exécuté (pas sauté faute d'asset) sur les deux hôtes — AArch64 et
   x86-64.
2. **Les listes de divergences connues sont vides ou tranchées** :
   `tests/known/` (via `tools/known_failures.py`) ne garde plus aucune
   rubrique « OPEN DEFECT » ; chaque ligne restante porte une décision
   écrite (manuel cité, ou capture de grade A attendue et nommée), et les
   cellules mises de côté par `#define` dans `tests/fpu040_test.cpp`,
   `tests/fpu_sanity.cpp` et `tests/moira_state_test.cpp` sont rendues ou
   retirées avec leur raison.
3. **Les planchers des vecteurs publics** (`floor` dans
   `tests/cpu_vectors/manifest.json`) ne baissent jamais ; ils montent à
   chaque correctif et chaque écart restant est expliqué.
4. **`cmake/pom68k_pending_gates.tsv` est vide** : chaque gate réécrit sur
   son cœur et enregistré, ou retiré avec sa raison au `CHANGELOG`.
5. **Chaque correctif de la file qui touche un comportement CPU est proposé
   chez Dirk** (ou couvert par lui et retiré de la file) ; ce qui reste dans
   la file est nommé et justifié.
6. **Les paliers passent** : `asset-none`, `cpu-vectors`, `m030`, `m040`,
   `etalon` et les etalons des machines 68000/68020, gates à assets
   exécutés et non sautés, sur les deux hôtes ; `ci.yml`, `macos.yml` et
   `nightly.yml` verts ; une exécution enregistrée dans `STATUS.md`
   (`tools/status_md.py --record-run`).
7. **Le temps est requalifié** sur ce cœur (`› Temps`) avant tout
   ré-épinglage d'écran.

L'interpréteur est l'oracle du JIT à venir : une ligne de justesse passe
avant une ligne de vitesse du même chemin. Qui gagne un arbitrage est écrit
(`CLAUDE.md § Evidence grades`, `oracle/README.md`) : le manuel du modèle
sur l'oracle, sauf exception connue.

### Boucle amont — la file de correctifs vers Dirk

Fil récurrent de toute la phase, pas une action unique. Pour **chaque**
défaut CPU, dans cet ordre :

1. Récupérer son `master` et lire ses nouveaux commits qui touchent
   `Moira/` **avant** d'écrire quoi que ce soit : il corrige en parallèle
   (son `58e0405b` a rendu un des nôtres inutile). Rebaser la file
   (`extern/moira/POM68K_VENDOR.md` § Updating the base) et retirer le
   correctif qu'il couvre.
2. Reproduire sur son arbre non modifié
   (`tools/dirk_moira/findings_repro.cpp`) ; un défaut qui ne s'y montre
   pas n'est pas le sien.
3. Citer le manuel verrouillé du modèle (grade B), ou nommer la capture
   qui manque (grade A ou F).
4. Écrire le correctif dans son style, un commit par correctif, exporté dans
   `extern/moira/patches/`, avec son gate ou son reproducteur dans
   l'inventaire de `POM68K_VENDOR.md`.
5. Le proposer en petite PR contre `master` (accord dans la discussion #36,
   2026-11-23), avec un test `Tests/Unit` tiré du reproducteur.
   **Le propriétaire voit et approuve le texte exact avant toute
   publication** (PR, commentaire GitHub, discussion #36).
6. Retirer le correctif de la file quand son `master` le couvre, puis
   rejouer `findings_repro` sur l'arbre vierge et l'arbre corrigé, et les
   paliers machines.

- [ ] **Proposer la file actuelle à Dirk, une PR par correctif.** Les
  correctifs de `extern/moira/patches/` (inventaire dans `POM68K_VENDOR.md`)
  partent un par un selon la boucle ci-dessus. Fusionnées : #42 à #45 le
  2026-11-24, #46 à #49 le 2026-11-25, #50 (`35f46bfe`, erreur de bus
  pendant une recherche de table), #51 (`ace3ef4a`, tampon de sortie de
  données 68020), #52 (`c6fbb4ea`, DBcc expiré) et #53 (`35d79ce1`, adresse
  de faute 68040, rebasée à sa demande) le 2026-11-28, #55 (`92abcb4`,
  adresse de faute 68030 logique), #56 (`bd510e0`, RTE et cycle de données
  complété, RM) et #58 (`22ab31b`, cycles RMW vus comme écritures par la
  MMU) le 2026-11-30, #59 (`09e11c7`, les
  fetches d'instruction du 68030 ne sont pas des cycles RMW pour la MMU) le
  2026-12-04 et #60 (`4587567`, RTE termine la reprise sur le 68030) le
  2026-12-05. La file sur `6fe8598` compte 20 correctifs locaux, suivis dans
  `extern/moira/patches/queue.tsv`.
- [ ] **Trois branches à soumettre**, après accord du propriétaire sur le texte
  exact : `6888x-fmove-out-mid-instruction` (`557ae27`, correctif 13),
  `trace-frame-fault` (`7f776c6`) et `reset-bus-fault` (`f448640`, les deux
  moitiés du 4). Branches poussées sur le fork `habib256/Moira`, rebasées
  sur `35d79ce1` le 2026-11-28 (`ctest -LE dasm` 24/24 chacune ; la seconde
  des deux moitiés du 4 fusionnée demandera un rebase de
  `BusErrorTests.cpp`) ; textes dans `extern/moira/pr-drafts/`. Deux vérifications chacune : les passer à
  quatre comme la première vague avant de poster. Les branches diffèrent
  des correctifs de la file (tests, documentation de Dirk, bit I/N de la
  trame 68000 pour la trace, ordre des notifications au reset) : à la
  fusion, rebaser la file et retirer ce que son `master` couvre. Détail :
  `CHANGELOG.md` 2026-11-27 et 2026-11-28.
  Questions pour la discussion #36, sans code : 3, 17, 7, 8, 2, 5. Restent
  locaux : 6, 9, 10, 12, 13, 14, 16, la moitié TRAPV du 1, et le 18 (RM
  des TAS/CAS/CAS2, PR possible après accord sur le texte).
- [ ] **Mesurer sur un vrai 68030 la limite d'une racine DT=1 avec FCL.**
  MC68030UM §9.7.1 la contrôle « regardless of the state of the FCL bit »,
  la figure 9-28, WinUAE et le cœur de Dirk non ; le cœur garde la lecture
  de Dirk et les cellules sont listées [F] (`tests/known/moira_rules_test.txt`).
  Un PTEST sur une adresse hors limite tranche (bits L et I du MMUSR) ; une
  PR chez Dirk seulement avec cette mesure. Branche locale prête :
  `mmu030-root-limit-fcl` (correctif, test unitaire, générateur RandomUAE).

### Couverture — ROM et systèmes

- [ ] **Inventorier d'abord la couverture prouvée sur ce cœur.** Pour
  chaque profil de `kMachineProfiles` : quel gate exécuté prouve son boot
  sur le cœur de Dirk, sur quel hôte, avec quel système ; et pour chaque
  version de Mac OS dont POM68K a un volume de référence, quels gates la
  démarrent. Les exécutions enregistrées dans `STATUS.md` datent toutes du
  fork : aucune ne prouve encore ce cœur, et ce fichier ne sait pas dire
  quels trous restent — l'inventaire est la première action, ses résultats
  vont au `CHANGELOG`, les trous trouvés deviennent des lignes ici.
- [ ] **Vérifier la mémoire virtuelle de Mac OS sur Quadra.** Liée au
  défaut prioritaire ci-dessous : un gestionnaire de mémoire virtuelle
  termine une écriture fautive depuis WB3 ; un boot 68040 avec la mémoire
  virtuelle active dit si le défaut touche un invité réel.

### Défauts ouverts du cœur

- [ ] **Prioritaire — faute d'écriture 68040.** Le 68040 termine une
  écriture fautive après l'instruction (le gestionnaire vide WB3,
  MC68040UM §8.4.6, §8.4.6.5) ; le cœur de Dirk relance l'instruction, qui
  applique deux fois un lecture-modification-écriture une fois le
  write-back fait (388 lignes de `tests/known/fault_transparency_test.txt`).
- [ ] **Faute de pipe d'instruction signalée à l'usage de l'étage**
  (MC68030UM §8.2.1, FB/FC) : le cœur faute l'instruction qui a préchargé et
  la relance, une instruction non idempotente (TAS, champ de bits, FPU) agit
  deux fois (38 lignes de `fault_transparency_test.txt`).
- [ ] **Bit LK du SSW 68040 pour TAS/CAS/CAS2** (MC68040UM §8.4.6.2 ;
  `SSW040::LK` défini, jamais posé). Le 68020/68030 pose RM depuis le
  correctif 15 (`CHANGELOG` 2026-11-27 (second)) ; le 68040 attend sa
  propre lecture du §8.4.6 (continuation après RTE comprise).
- [ ] **Faute de donnée relative au PC (PR #42).** Son commentaire cite
  MC68020UM §6.2.1 pour la faute de donnée relative au PC, ce qui est une
  inférence (meilleur appui : MC68030UM §6.1.2) — et le chemin 68030 de
  Moira signale encore une telle faute FB|RB (revue du 2026-11-24 ;
  reproducteurs hors dépôt, scratchpad de session `pr-review/`).
- [ ] **Un correctif de la file contredit un test de Dirk.** Le 13
  (débordement de division 68000, preuve SingleStepTests seule) fait
  échouer `StackFrame / 68000 exception frames match real hardware` (cas
  `addrerr30` : SR $2012 au lieu de $201A). Trancher avant toute PR. (Le
  tampon de sortie de données 68020, qui faisait différer `ExceptionUAE020`
  sur `frame.dob`, est tranché : Dirk a fusionné #51 le 2026-11-28.)
- [ ] **Les etalons AFP du Quadra 605 dépendent d'un décalage de 4
  cycles.** `q605_afp_rename_etalon` et `q605_afp_outage_resource_etalon`
  échouaient au second cycle de connexion quand la charge du mot jeté d'un
  DBcc expiré passait d'une instruction à la suivante (`CHANGELOG`
  2026-11-29). Trancher : course du client AppleShare invité, du serveur
  AFP de POM68K, ou gate dont la réussite tient au timing exact ; un
  balayage de la cadence (`taskset` + variation du seul budget) le dira.
- [ ] **[F] Largeur de port des wrappers 68040 et moitié 68040 du
  correctif 13.** `Moira040Cpu` répond `DSACK_16` (explicite depuis le
  2026-11-26, valeur héritée de Moira), contre MC68040UM §7.2 (p. 7-3 :
  pas de dimensionnement dynamique, mémoire « 32 bits wide ») ; `Cpu020`
  répond 32 bits. `readInstr()` facture 4 cycles Moira par mot
  d'instruction lu sur un port étroit : toute la cadence des machines 68040
  en dépend, réglée avec `cacheBoost_`. Le correctif 13 a sa preuve [B]
  pour le 68020/68030 (MC68020UM Table 5-6, §8.2.7, §8.2.15, §8.2.17 ;
  MC68030UM Table 7-6, §11.6.7, §11.6.15 : le mot jeté est un préchargement
  ordinaire) et n'y change rien ; sur 68040 il ne coûte que par ce port 16
  bits (`CHANGELOG` 2026-11-26 (seventh)). *Tranche : une référence
  (TimeDBRA ou Speedometer d'un vrai Quadra, ou MAME) et une recalibration
  qui passe à 32 bits et rerègle `cacheBoost_` dans le même commit ; un
  port 32 bits déplace la cadence de tous les gates 68040.*
- [ ] **Deux lectures jetées non facturées** (relevées le 2026-11-26) :
  ANDI/ORI/EORI vers SR (`execAndisr`) lisent le mot jeté en espace
  données sans la facturation de `readInstr()`, contre MC68020UM §8.2.16
  (15(0/2/0) au pire, deux préchargements) ; `jumpToVector()` lit le
  premier mot du gestionnaire par une lecture programme simple, hors cache
  d'instructions. Mesurer l'effet sur `icache020_test` avant tout
  correctif (chez Dirk : même boucle amont).
- [ ] **« Lire le presse-papiers de l'invité » peut lire le scrap d'un
  autre processus.** `readGuestScrapText` lit les globales $960 du
  processus en cours ; sur une image avec un processus d'arrière-plan
  (MyEyes), une trame sur deux rend son scrap périmé. Inféré du chemin
  partagé avec le gate, non reproduit dans la GUI : reproduire, puis
  attendre que l'application de premier plan tourne avant de lire.
- [ ] **Continuation après RTE quand DF est effacé au-delà du cycle
  terminé** (MC68030UM-1989 §8.2.2) : rubriques « Restart model » de
  `berr020_test`, `berr030_test` et `fault_transparency_test` ; sur la
  liste de Dirk après sa version (discussion #36).
- [ ] **FBcc/FDBcc 68040 non pris avec un déplacement impair : aucune
  erreur d'adresse (D28).** Le cas pris est corrigé chez Dirk (PR #47,
  `bf98107f`, 2026-11-25) : les 25 vecteurs 68030 et les 14 vecteurs 68040
  pris ont quitté `@OPEN D28`. Reste MC68040UM-1993 §8.2.2 (p. 221) :
  « this includes … an odd branch offset that is not taken » — 33 vecteurs
  `@OPEN D28` de `sst68040_fpu.known`, en accord avec WinUAE. Contenu du
  cadre [F].
- [ ] **D29, question ouverte : l'octet EXC du FPSR avant le Line-F d'un
  EA $3D-$3F en forme mémoire sur 68030.** Le cœur garde l'octet comme
  WinUAE, le fork l'effaçait (MC68881UM-1989 §2.3.3, p. 42 : effacé « at
  the start of most operations ») ; aucun passage ne dit si l'effacement
  précède le transfert d'opérande que le 68030 avorte (MC68030UM-1989
  §10.4.9, p. 531), ni ce que fait un mot de commande non défini (MC68881UM
  §4.7.1.7, p. 191). 26 vecteurs `@OPEN D29` de `sst68030_fpuraw.known`.
  *Tranche : une capture sur 68030 + 68881/68882.* La forme registre à
  registre valide s'exécute, comme le voulait le fork (5 lignes simples).

### Listes de divergences connues

Chaque ligne d'une liste se corrige (correctif de la file), se tranche
(manuel cité dans la rubrique) ou attend une capture nommée.

- [ ] **Classer les vecteurs SST en désaccord, fichier par fichier.** Les
  13 gates `sst*` se jugent contre un plancher d'accord par fichier de
  corpus (`tests/sst_floors/<gate>.tsv`, `tests/SstFloors.h`) : un fichier
  sous son plancher, un fichier sans ligne ou une ligne sans fichier, une
  règle `--known` violée font échouer ; une hausse s'imprime (`RAISE`) et se
  reporte à la main. Mesuré le 2026-11-24 sur aarch64 (base `863b8d02`),
  accord / total / tranchés : `sst68000` 856 621 / 1 000 058 / 3 736 ;
  `sst68030` 2 265 / 3 082 / 16 ; `_solo` 3 583 / 5 592 / 16 ; `_fpu2`
  3 453 / 6 000 / 30 ; `_fpuh` 3 740 / 6 000 / 27 ; `_fpuraw` 1 646 / 6 000 /
  148 ; `_rmw` 2 452 / 6 000 / 0 ; `sst68040` 5 929 / 7 200 / 21 ; `_8k`
  3 019 / 4 000 / 6 ; `_fline` 1 095 / 4 500 / 0 ; `_fpu` 2 956 / 7 500 /
  154 ; `_fpu2` 2 656 / 6 000 / 22 ; `_fpuh` 2 671 / 6 000 / 24. Les
  chiffres du jour sont dans `CHANGELOG` 2026-11-26 ; depuis le
  2026-11-26 (fifth), un vecteur `@D23a` qui s'accorde compte comme
  accord. Reste à
  classer chaque désaccord, en commençant par les plus grandes familles
  (68000 : `RTE`, `RTR`, `CHK`, `MOVEM.l`, `RTS`, `BSR` ; 68030 : `rmw_*`,
  `fpuraw_*`, `fpu2_*` ; 68040 : `fline_identity` à 0 / 1 500,
  `fpuraw_identity`, `fpu2`/`fpuh`) : défaut du cœur → correctif pour Dirk
  avec la citation du manuel ; lecture du corpus → tranché (`.known`) ;
  inconnu → capture nommée. Les 98 vecteurs D28/D29 où le cœur suit
  WinUAE sont rejugés (2026-11-24) : lignes `@OPEN` (comptées « open »,
  ni accord ni tranché), § Phase 1 › Défauts. Les autres lignes D28/D29
  échouent désormais pour d'autres raisons (prédicat $20-$3F → Line-F, bit
  U d'un descripteur) : à reclasser.
- [ ] **Les vecteurs tranchés ne sont tenus par aucun plancher** (décision
  du propriétaire) : `@D12` (et `@SR` sur `sst68000`) sont comptés à part ;
  un vecteur tranché qui cesse de s'accorder avec la règle passe inaperçu
  sous `--floors`. Les compter comme accord, comme `@D23a` désormais, ou
  donner un plancher au compte tranché.
- [ ] **`moira_rules_test`** (`tests/known/moira_rules_test.txt`, 330
  échecs) : cellules du fork, non revues une à une sur ce cœur — contenus
  de cadre du modèle de continuation, lectures WinUAE, détails PTEST/MMUSR,
  temps, défauts possibles.
- [ ] **`berr030_test`** : les lectures WinUAE épinglées par le fork sans
  phrase du manuel (format de cadre d'un PMOVE en écriture traduite qui
  faute, image brute de FP7, ordre de bus d'un FMOVEM indirect) — à revoir
  contre MC68030UM.
- [ ] **`berr020_test`** : la rubrique « Ruling » (ordre des mots d'un long
  en `-(An)`, MC68020UM-1992 §5.2.1) est tranchée ; vérifier qu'elle ne
  cache rien d'autre.
- [ ] **`icache020_test`** : totaux de cycles notés [F] (modèle du fork,
  aucune capture de bus) et remplissage du cache au premier fetch d'un
  gestionnaire d'exception ; les boucles du manuel passent (PR #43 et #45
  chez Dirk, correctif 1). *Bloqué pour les totaux : un TimeDBRA d'un vrai
  Mac II ou LC, ou une capture de bus* — y compris le +6 d'un port étroit et le DSACK par
  région de la GLUE (32 bits) et du V8 (16 bits).
  Constat du 2026-12-08 (x86-64, avant comme après le rebase sur
  `6fe8598`) : 10 des 12 lignes de cycles 68020 de sa liste connue ne se
  produisent plus ; la liste n'a pas été réduite, décision du
  propriétaire.
- [ ] **Cellules `#define` à zéro** : `fpu040_test` (type de donnée non
  supporté, vecteur 55, et cadres exceptionnel/BUSY — sur la liste de
  Dirk ; ordre FMOVEM 040 de WinUAE ; prédicat FScc sans source),
  `fpu_sanity` (temps FPU, MC68882UM Table 8-3 ; 68882 interrompu en cours
  d'instruction, format $9), `moira_state_test` (verrous du fork,
  continuation 040, modèle de cache 040, FPU BUSY 040, 68882 interrompu).

### Gates en attente

`cmake/pom68k_pending_gates.tsv`.

- [ ] **Décider du modèle de cache 68040 au-dessus du cœur**
  (`cache040_test`), avant le JIT : le cœur de Dirk n'émule pas les caches
  68040 ; le modèle du fork (`0139930a`, `docs/CACHE_040.md`) et ses lignes
  de `› Justesse 68040` en dépendent.
- [ ] **Réécrire `mmu040_atc_test` sur son MMU040.**
- [ ] **CALLM/RTM** (`callm_rtm_test`, `moira_interp_callm_rtm_test`) :
  talons chez lui, inutilisés par Mac OS — un gate réécrit ou un retrait
  motivé.

### Couche Macintosh

- [ ] **Remplacer `src/Mmu030Walk.h` par `MMU::peek`** (Dirk, `5fde078`),
  en gardant la lecture des pages superviseur pour le débogueur
  (`src/Mmu030Peek.h`).
- [ ] **Dédupliquer les wrappers 68030.** Les quatre wrappers 040 partagent
  `Moira040Cpu.h` ; `RbvCpu`, `VaspCpu` et `SonoraCpu` partagent
  `Moira030Cpu.h` (`CHANGELOG` 2026-11-21). Restent : `Cpu030` (LC II),
  `Pb030Cpu` et `MscCpu`, dont la cadence diffère vraiment (paquets de 256
  cycles sous le Power Manager, reset tenu par le PMU) ; la sonde
  coprocesseur FC = 7 émulée dans deux wrappers (`Cpu030`, `Pb030Cpu`) —
  à requalifier : le cœur de Dirk émet-il les cycles d'espace CPU ?
- [ ] **Décider l'hybride 68LC040 + 68882 logiciel.** Défaut produit des
  LC 475/575/580 et Centris 610/650, combinaison qui n'existe pas en
  matériel ; un vrai `NONE` boote déjà le Quadra 605
  (`q605_barefpu_boot_etalon`) ; l'option est de la configuration POM68K,
  hors de la file depuis le 2026-11-24 (`src/MoiraCompat.h`,
  `setLC040SoftFpu`).

- [ ] **Câblage CIIN encore [F] sur dix cartes 68030** (`docs/CACHE_BUS_030.md`
  § 2, chaque `*Memory::ciin()` le cite ; `ciin_board_test` tient la réponse
  `false`). IIx, IIsi, IIfx, Mac TV, LC III/III+/520/550/Color Classic II,
  IIvx/IIvi, PowerBook 145/145B, 160/165/180, 165c/180c, Duo de production
  et PowerBook 150 : *se règle par* le schéma de chaque carte (ou une
  Developer Note qui nomme la broche) ; la Duo EVT et la feuille de rappel du
  SE/30 d'origine sont à relire.
- [ ] **/CDIS : ce qui reste [F] et la proposition amont.** Modélisé le
  2026-12-03 (correctif 16 de la file, relais VIA2 PB0 de `MacIIMemory`,
  `icache020_test` § `checkCdis`, `glue_cdis_test`). Restent : le niveau de
  la broche quand PB0 est une entrée (pris comme relâché ; *se règle par* le
  niveau d'entrée du 65C22 sur ce net, un voltmètre sur une vraie carte), la
  latence de la broche et l'écriture qui touche une entrée pendant qu'elle
  est levée (*se règle par* une capture sur 68030), et le câblage des cartes
  non lues (`docs/CACHE_BUS_030.md` § 8 items 1-3). Proposer la branche
  `68030-cdis` à Dirk (brouillon `extern/moira/pr-drafts/68030-cdis.md`,
  jamais publié sans l'accord du propriétaire sur le texte exact).
- [ ] **Registres TT 68030 : ce qui reste.** Les TT actifs avec TC.E = 0
  sont chez Dirk depuis sa PR #65 (2026-12-11) ; le OU des bits CI est le
  correctif 18 de la file.
  Vendus le 2026-12-03 (TT actifs avec TC.E = 0, MC68030UM § 9.7.3 ; bits CI
  de deux registres qui concordent combinés en OU, § 9.3 ;
  `icache020_test` § `checkTransparentCi030`). Restent : proposer le second à Dirk
  (branche `68030-tt-both-match`, `4ef9f2f`, à rebaser sur `990e3d5`,
  brouillon dans `extern/moira/pr-drafts/`,
  jamais publiés sans l'accord du propriétaire sur le texte exact) ; le
  palier machines complet sur la file à 21 correctifs ; les [F] du chemin
  machine — l'état TTx/CACR au premier chargement de TC au démarrage et sur
  le chemin de réveil des PowerBook, où les TTx sont chargés juste avant TC
  (*se règle par* une trace `didChangeCACR` et des registres MMU à ces deux
  instants) ; le comportement des TTR du 68040 avec TC.E = 0 (cœur
  inchangé ; *se règle par* la section des TTR du MC68040UM et un
  reproducteur) ; MMUDIS, que le cœur ne modélise pas (*se règle par* le
  câblage de la broche sur chaque carte 68030).
- [ ] **L'instruction RESET efface TC.E, TT0.E et TT1.E dans le cœur de
  Dirk** (`execReset`, son commit `78f4896`, affirmé par son test « Enable
  Disable ») — MC68030UM § 8.1.1 (p. 413), § 7.8 (p. 407) et § 5.10.1
  (p. 301) disent que l'instruction ne modifie aucun registre interne. Choix
  délibéré de sa part : à lui soumettre en discussion avant tout correctif ;
  vérifier d'abord ce que les ROM Macintosh attendent après un RESET.
- [ ] **Terminaison de bus par région : basculer chaque carte.** Le cœur
  sait le dire depuis le 2026-12-03 (correctif 17 de la file, délégué
  `sterm()`), et chaque `*Memory` 68030 répond par son `busPort()` statique,
  relayé par `pom68k::boardBusPort` (`src/MoiraCpu.h`) ; toutes rendent
  encore la réponse d'avant. `tests/bus_port_board.tsv` porte, par carte et
  région, le matériel noté et la valeur modélisée ; `bus_port_board_test`
  liste les 15 lignes où ils diffèrent, et `grep -rn bus-port-pending src/`
  les classes. Un basculement = la colonne « model » et le `busPort()` de
  la carte changent ensemble, puis on requalifie ses etalons ; un écran
  épinglé qui bouge (`tools/pixel_pins.tsv`) est l'arbitrage du
  propriétaire, jamais un réalignement d'office. Dans l'ordre :
  1. **GLUE (IIx, IIcx, SE/30 ; II et II FDHD pour la largeur)** : RAM et
     ROM 32 bits DSACK (`0`, plus de rafale, +1 horloge par remplissage
     d'instruction sur 68030), I/O 8 bits [B]. La réponse doit décoder
     comme la carte : en mode 24 bits la GLUE replie l'adresse
     (`physAddr()`), donc `busPort()` devient une fonction membre ici.
     Etalons : `iix_boot`, `iicx_boot`, `se30_boot`, leurs `*_agent_boot`,
     `*_cimap`, `iicx_824_8bit` ; `macii_*` et `maciifdhd_*` (largeur I/O).
  2. **V8 (LC, LC II, Classic II)** : ROM 32 bits DSACK (largeur [F] :
     câblage B, code DSACK du V8 inféré ; à trancher avant ou à basculer en
     le disant). Etalons : `lc_boot`, `lcii_boot`, `classic2_boot`, leurs
     agents, `lcii_asc_chime`, `lcii_simcity`, `lc_prober_oracle`, cimap.
  3. **PowerBook 140/170 (Jaws)** : RAM 32 bits DSACK [B] (145/145B [F] :
     même lecture). Jaws et Niagra/Pangola partagent `Pb030Memory` :
     la réponse prend le modèle de la carte. Etalons : `pb140_boot`,
     `pb170_boot`, `pb145*_boot`, `interp_pb14*`/`interp_pb170_boot`, agents.
  4. **IIci, IIsi (RBV)** : RAM 32 bits `STERM | CBACK` (rafale réelle avec
     CACR $3111), I/O du IIci 8 bits [B]. Etalons : `iici_boot`,
     `iisi_boot`, `interp_iisi_boot`, agents, cimap.
  5. **IIfx** : RAM et ROM 32 bits `STERM | CBACK` [B] ; I/O OSS en DSACK,
     largeur [F]. Etalons : `iifx_boot`, `interp_iifx_boot`,
     `iifx_input_etalon`, agent, cimap.
  6. **Duo 210-270c, PowerBook 150 (MSC)** : RAM 32 bits `STERM | CBACK`
     (lu sur la carte EVT ; production [F]), I/O 8 bits [B]. Etalons :
     `duo*_boot`, `interp_duo230_boot`, `duo230_sleep_etalon`,
     `duo_persist`, `duo_soak`, `msc_parity_test`, agents, cimap. Les Duo
     280/280c (68040 sur `MscMemory`) relèvent du recalibrage 68040.
  Les budgets de trame d'agent et les `*_cimap*` suivent chaque bascule.
- [ ] **Terminaison : ce que le correctif 17 laisse au cœur** (correctifs
  séparés, chacun avec sa preuve manuel et son test) : une erreur de bus sur
  un mot suiveur de rafale ne prend pas d'exception, l'entrée reste
  invalide (MC68030UM § 6.1.3.2, p. 319 ; `burstFill()` laisse filer la
  `BusError` de `read32`) ; pas de CBREQ au premier accès d'un opérande à
  cheval sur deux lignes (§ 6.1.3.2, p. 318 ; Moira lance la rafale) ; le
  remplissage depuis un port 8 bits (quatre cycles DSACK, au moins
  12 horloges, chargé +2 +4) ; le remplissage du 68020, toujours DSACK
  (3 horloges au moins, MC68020UM § 5) mais chargé +2 comme un cycle
  STERM du 68030.
- [ ] **Terminaison : les [F]** — coût des mots suiveurs d'une rafale (non
  facturés ; *se règle par* une mesure sur un 68030 à mémoire STERM, IIci) ;
  CBACK relâché tôt, CIIN ou BERR sur les cycles 2-4 (§ 6.1.3.2, la carte
  décide sur la première adresse) ; états d'attente par carte (Jaws « two
  wait states », carte cache du IIci 5-2-2-2) ; largeurs et terminaisons
  non lues (`docs/CACHE_BUS_030.md` § 8 items 4-6 : code DSACK du V8 par
  région, ROM du IIci/IIsi, NuBus via le NuChip/BIU, Color Classic, Mac TV,
  Sonora, VASP, Niagra, Pangola, Duo de production) ; proposer la branche
  `68030-bus-termination` à Dirk (brouillon
  `extern/moira/pr-drafts/68030-bus-termination.md`, jamais publié sans
  l'accord du propriétaire sur le texte exact).

### Temps — le modèle de débit 030/040

À requalifier en entier sur le cœur de Dirk : la surcouche de temps du
fork (`pomIcache`) est inerte, le cœur compte les cycles 020/030 avec son
propre cache (PR #43 et #45, correctif 1), et les empreintes machine ont
bougé.

- [ ] **Requalifier le facteur `cacheBoost` (×4).** Il compensait le modèle
  sans cache du fork. Mesurer le temps CPU au Finder par carte avant de
  ré-épingler d'autres écrans. Contexte : sur le LC II du fork, TimeVIADB
  `$030F` contre `$0187` chez MAME, TimeDBRA `$28C9` contre `$0F4A`
  (`CHANGELOG` 2026-10-02 (late night)) — même cause que la course ADB du
  Centris (§ Fidélité) et que l'ordre d'allocation du tas système. IIx,
  IIcx, SE/30 (`Cpu020`) et IIfx n'ont pas de boost. *La calibration
  absolue reste bloquée par un chiffre matériel (TimeDBRA/TimeVIADB d'un
  vrai LC II, Centris ou Quadra).*
- [ ] **Sortir le coprocesseur externe et le temps de bus de données du
  boost.** *À reproduire, à requalifier sur le cœur de Dirk* (le chemin
  du fork, `sync` puis division dans `flushTicks`, n'existe peut-être plus
  sous cette forme) : le 68882, puce distincte, ne doit pas aller quatre
  fois trop vite en temps machine. `DEV.md` § 1.2 pose la règle pour un
  cycle VIA.
- [ ] **Donner au 68040 ses propres coûts.** Sur le fork, le FPU intégré
  était facturé aux tables du MC68882 (FADD 56 cycles, FSQRT 110), les
  marches de tables ne coûtaient rien, CINV/CPUSH/MOVE16 étaient un forfait.
  *À requalifier sur le cœur de Dirk.*
- [ ] **Affiner le temps du 6888x.** 68881 du Mac II facturé aux tables du
  68882, concurrence du 68882 non modélisée, cycles 030/040 jamais comparés
  à l'oracle ; temps FPU absent du cœur de Dirk (`fpu_sanity`,
  `POM68K_FPU_TIMING`). *À requalifier sur le cœur de Dirk.*
- [ ] **Vérifier le double comptage du temps en mode cache actif.** *À
  reproduire, après la décision sur `cache040_test`.* Sur le fork,
  remplissage (8) et push (2 par long) s'ajoutaient à des tables qui
  facturent déjà chaque accès, multipliés par le boost ; le boot cache actif
  n'atteignait pas le Finder dans le budget de cinq milliards de cycles
  invités.
- [ ] **Latence de prise d'interruption (`irqDelay` = 2 sur le fork).**
  Profondeur empirique réglée sur SimCity 2000, dont le symptôme a reçu
  ensuite une autre cause (Egret, `CHANGELOG` 2026-07-17). Le membre est
  inerte dans `src/MoiraCompat.h` : *à requalifier sur le cœur de Dirk* —
  mesurer si un invité en dépend, sinon retirer le membre ; un modèle de
  latence IPL vient d'une trace matérielle.
- [ ] **Rendre le PIC1654S des cartes DjMEMC indépendant du découpage en
  tranches, puis leur porter l'échéance VIA.** Q630 et Q700/900/950 l'ont
  (`CHANGELOG` 2026-11-07 (seizième)) ; sur les Centris 610/650 et Quadra
  610/650/800 elle a été retirée : tout changement de la tranche déplace la
  réponse de l'ADB (`adb.dev2.service` des Prober q800 puis q610 contre
  MAME, bissecté). Le temps du PIC doit être fonction du temps machine ; un
  gate qui découpe la même fenêtre en deux tailles de tranche et compare le
  flux ADB le prouvera, puis la recette (`CHANGELOG` 2026-11-07
  (quatorzième)). Reproducteur au 2026-11-22 (fork, JIT) :
  `centris_soak_etalon` rouge sur le M4 (`a64`), vert sous Rosetta (`x64`)
  — à rejouer sur ce cœur. Reste nommé sur le Q605 : les lectures
  53C96/ASC/DAFB et les octets pseudo-DMA voient l'appareil là où le
  dernier flush l'a laissé (retard ≤ une tranche) ; le modèle de
  `syncSwimFromCpu` l'effacerait pour le 53C96 et l'ASC au prix du débit
  sérialisé (`scsiDebt_`, `q605_event_scheduler_test`).
- [ ] **Modéliser l'intervalle hors tension du power cycling des PowerBook
  030.** Le réveil est un reset immédiat (`Pb030Memory::consumeReset`) :
  1,29 M de resets par boot de PowerBook 180 (mesure du fork), le
  processeur tourne dans le chemin de réveil de la ROM au lieu d'attendre
  l'interruption suivante. Changement de temps machine : son témoin (ROM :
  la séquence d'endormissement ; MAME `jaws_w` @ révision à nommer) et un
  ré-épinglage éventuel des écrans.

*Obsolète :* « Rapprocher `PomIcache` du MC68030UM » — la surcouche de cache
du fork est inerte (`src/MoiraCompat.h`) ; le cache du cœur de Dirk se juge
par `icache020_test` et sa liste connue (§ Phase 1 › Listes).

### Socle de preuve CPU

Les gates sans Macintosh (`sst68000`/`030`/`040`, `fpu_sanity`,
`fpu040_test`, `berr030_test`, `moira_rules_test`,
`fault_transparency_test`, et ceux en attente) sont la preuve qui voyage
avec le cœur ; les grands corpus sont épinglés dans
`tests/sst_corpora.lock` et restent des assets optionnels.

- [ ] **Activer la RAM stricte dans le replay public.**
  `tools/cpu_vectors.py replay` ne passe pas `--strict-ram` (les gates
  `sst68030`/`sst68040` le font). Sur le fork, le corpus public 030 passait
  1127 / 1128 avec ce contrôle (`$2010A3` vaut `$09` au lieu de `$01`,
  vecteur `rmw/identity seed=2026111532 #15 geometry=4k-2level-long`). *À
  requalifier sur le cœur de Dirk*, dont les vecteurs publics tournent
  contre un plancher. Ne pas faire d'exception de vecteur entier pour
  rendre le contrôle vert.
- [ ] **Rejuger les décisions prises contre un manuel, là où aucun gate ne
  tombe.** Exceptions connues (`oracle/README.md § Rulings taken against a
  manual`) : D30 (trappe de type de donnée immédiate), D44 (CAS2 `Dn:Dn`
  sur 68040), et la sortie anticipée de DIVS sur 68000, tenue par le
  correctif 14 en mode `DEFAULT`. La renverser demande une preuve de
  grade A, ou une divergence déclarée sans perdre de vecteur. L'ASR 68000
  au-delà de la largeur suit le manuel depuis le 2026-11-24 (C et X = le
  signe ; les 3 736 vecteurs du corpus qui disent 0 sont listés dans
  `tests/sst68000.known`) : *reste à trancher par une capture sur un vrai
  68000* (`ASR Dn,Dm`, Dn ≥ 9, octet négatif). Reste aussi à passer au crible les
  règles 6888x que l'audit soupçonne : FPIAR, vecteur d'exception gardé
  armé, longs internes de FSAVE IDLE, PTEST niveau 0, PMOVE TC invalide
  (le bit 9 du SSW est tranché réservé, `CHANGELOG` 2026-11-24).
- [ ] **Rendre les corpus épinglés d'origine récupérables.** `sst68030_solo`
  et `sst68040_8k` se régénèrent depuis l'arbre (recette dans
  `tests/sst_corpora.lock`). Les deux corpus d'origine (`sst68030`, 116 Mo ;
  `sst68040`, 315 Mo) n'ont pas de recette et n'existent que sur deux hôtes
  et le disque privé : les publier (asset de release, sortie WinUAE sans
  donnée Apple), ou les remplacer par des corpus à recette.
- [ ] **Donner au corpus FPU du 68040 les exceptions armées et les
  caches.** `sst68040_fpu` pose FPCR avec des exceptions armées sur un
  vecteur sur dix seulement, et aucun corpus 68040 n'a `cacr` ≠ 0 : les
  caches porteurs de données n'ont que `cache040_test`, en attente.
- [ ] **Couvrir le 68020 nu par l'oracle.** Aucun corpus 020 ;
  `callm_rtm_test` (en attente) et `berr020_test` tiennent des règles
  ciblées. Le fetch à file de préfetch repose sur les boots Mac II et LC.
- [ ] **Décider ce que fait un 68010 interrompu avec une pile impaire.** Vu
  sur le fork en écrivant `oddStackInterruptFrame` (`CHANGELOG` 2026-11-13
  (tenth)) : interruption prise, handler jamais atteint. Un 68010 a un bus
  16 bits : erreur d'adresse attendue. Aucun Macintosh n'a de 68010 ; *à
  requalifier sur le cœur de Dirk*, à trancher avec l'amont et NeoST.
- [ ] **Donner des vecteurs à plusieurs instructions aux autres états en
  vol.** `fuzz030.py`/`fuzz040.py --steps` et le champ `steps` existent ;
  ils tiennent D24 (`sst68040_fpu2`) et les exceptions postées du 6888x
  (`sst68030_fpu2`). Il y faut des familles dont la première instruction
  arme l'état : ATC (remplacement, bit S), pipe de préfetch, verrou du RTE
  $B du 68030.
- [ ] **Obtenir une preuve indépendante du 6888x.** Le FPU de Dirk a sa
  propre arithmétique (`extern/moira/Moira/FPU/`, conversions entières
  d'après Berkeley SoftFloat) : *à requalifier* — ce que valent encore
  l'oracle WinUAE et `fpu_sanity` comme juges. L'interruption en cours
  d'instruction (format $9, BUSY) n'a plus de gate (`POM68K_FPU_MIDINSTR`).
  *Bloqué : vecteurs d'un vrai 68881/68882, ou une seconde référence
  numérique.*

### Justesse 68030, 68020 et 6888x

Ces lignes ont été écrites sur le fork : chacune est *à requalifier sur le
cœur de Dirk* — son comportement d'abord, puis correctif de la file, ligne
de liste connue ou capture attendue.

- [ ] **Relever le cycle d'opérande d'un champ de bits de trois octets.**
  MC68030UM-1989 § 11.6.14 compte un seul cycle sous cinq octets et le bus
  020/030 a un SIZ de trois octets ; le fork et l'oracle émettaient un mot
  puis un octet (`execBitFieldEa`). *Bloqué : capture de bus de
  `BFEXTU (An){0:24}` sur un vrai 68030 ou 68040.*
- [ ] **RTE $B : le RMW verrouillé à DF effacé.** WinUAE tient
  l'instruction pour finie, le manuel suggère de continuer avec le tampon
  d'entrée ; trancher sur un vrai 68030 (TAS sur page protégée, DF effacé
  par le gestionnaire). Dépend de la continuation (§ Phase 1 › Défauts).
- [ ] **Transparence des fautes : les angles morts du gate.** Hors champ de
  `fault_transparency_test` : (1) le store d'un champ de bits sur 68040
  (PC de l'instruction et WB3 valide : BFCHG basculerait deux fois) — [F] ;
  (2) les stores de CAS et CAS2 sur 68040 ; (3) un MOVEM qui charge son
  propre registre de base ou d'index avant qu'une lecture suivante faute
  (ruling D34) ; (4) les opérandes décimaux condensés du FPU.
- [ ] **TRAPV pris en fin de page sur 68030.** `opcells.py generate --set
  classes --pagend --seed 8101` : le fork prenait la faute de bus de son
  second mot de remplissage, l'oracle le trap (10 vecteurs). Sur 68040 le
  ruling D39 donne la faute d'accès.
- [ ] **Rendre le 68020 nu transparent à une faute suivie d'un RTE nu.** Un
  vrai 68020 rejoue le cycle quand DF, RB ou RC est resté armé ([B]
  MC68020UM-1992 §6.2) ; le fork n'y modélisait que les cycles terminés par
  logiciel (`berr020_test`). Ajouter la ligne 68020 à
  `fault_transparency_test` une fois la reprise écrite.
- [ ] **Confirmer RTR sur un vrai 68030 (D45).** [F] : A7 vu par le
  gestionnaire quand l'adresse de retour faute (`oracle/README.md`,
  `disputes/NOTES.md`).
- [ ] **T0 : les restes.** (1) un FBcc pris vers une cible impaire sous
  T0, 68030 : l'oracle trace d'abord, le fork levait l'erreur d'adresse
  (11 vecteurs sur 12 000 `random/off seed=31`) ; (2) sur 68040, `MOVEC
  Rc,Rn`, `MOVE USP,An`, FMOVEM depuis la mémoire et FRESTORE ne tracent pas
  chez WinUAE, [F] ; (3) le 68020 nu n'a que `moira_rules_test` ; (4) STOP
  sous T0 quand le SR chargé ne change rien : tranché pour le manuel, un
  vrai 68030/68040 le confirmerait.
- [ ] **Comprendre les mots d'état internes d'un MOVES indexé en faute.**
  `opcells.py generate --set ea --mmu tt --seed 5401 --n 15`, vecteur
  « op=MOVES_B.ixb #1584 » (68030) : différent dans les seuls mots internes
  de l'oracle (`CHANGELOG` 2026-11-20 (second)). [F] ; sans effet invité
  connu.
- [ ] **Trancher CAS2 `Dn:Dn` sur 68040 (D44).** Le manuel (M68000PRM-1992,
  CAS2) met l'opérande mémoire 1 pour toute la famille, WinUAE l'opérande 2
  sur le 68040. Décision du mainteneur ou d'un vrai 68040. Même question,
  sans manuel, pour `MULx.L Dn,Dm:Dm` sur 68040.
- [ ] **Confirmer `LINK A7` sur un vrai 68030 (D42).** M68000PRM-1992 :
  A7 décrémenté ; la table 68030 de WinUAE empile A7 d'origine. [F] : un
  68030 réel, ou l'ordre du microcode.
- [ ] **Généraliser le report du pipe de préfetch.** Le fork capturait
  quatre mots après PMOVE TC/CRP/SRP seulement (`mmuCapturePipe`, absent
  du cœur de Dirk), pour un idiome de la ROM LC II ; PFLUSH, une écriture
  de TT ou une cible de saut n'avaient rien.
- [ ] **Décider le sixième bit du prédicat FBcc du 68040 sur preuve.**
  Réglé pour le 6888x (MC68881UM-1989 §4.7.3, Table 4-20, note 3) ; le
  MC68040UM-1993 ne dit rien du bit 5. *Tranche : FBcc `$F2A1` sur un
  vrai 68040.*
- [ ] **[F] Cadre 68030 d'une faute sur la seconde page d'un accès mal
  aligné.** Depuis la PR #62 de Dirk (`d34a1b6`, 2026-12-09, qui remplace
  l'ancien correctif 15), le 68030 empile l'adresse du cycle fautif
  (MC68030UM §8.2 muet) ; la Figure
  8-9 (« Size Code for Data Cycle ») peut se lire comme les 1 à 3 octets
  restants du cycle fautif, comme le lit le correctif 10 (SIZ 3 octets =
  %11 n'a pas de constante SSW030 dans Moira). Si un gestionnaire termine
  le cycle par logiciel (DF effacé), le rejeu des cycles complétés de
  `readBus()`/`writeBus()` (correctifs 3/9, branche `completed.addr == addr
  + 2`) ne reconnaît qu'un second MOT à addr + 2 : pour un franchissement à
  l'octet 1 ou 3 il fusionnerait les mauvais octets. Une /BERR de la carte
  sur la seconde page empile l'adresse physique et SIZ_L (test « rest » du
  correctif 10). `misalignedAccessAcrossPages` épingle FA et DF, pas SIZE.
  *Bloqué : un vrai 68030, accès long qui franchit vers une page invalide
  aux décalages 1, 2 et 3, et vers une page dont la carte répond /BERR —
  SSW SIZE et SP+$10.*
- [ ] **[F] Adresse de faute 68030 d'une /BERR après traduction.**
  Sur 68020/68030, la trame garde l'adresse que l'hôte signale, physique
  après traduction : #53 (fusionnée, `35d79ce1`) ne change que le 68040 ;
  `completeBusError()` reçoit désormais l'adresse logique, dont le 030 ne
  se sert que pour reconnaître le second mot (correctif 10).
  MC68030UM-1989 lu (Table 8-7, §8.1.2, §8.2.1-8.2.3, §9, §9.10.3) : aucune
  phrase ne dit logique ou physique ; les gestionnaires de la ROM
  (`PrimaryInit.a`, `SlotMgr.a`) ne comparent que l'octet fort de `DFAddr`
  en mode 32 bits. Pas de changement (`CHANGELOG` 2026-11-26 (third)).
  Dépendent de la réponse : le rejeu des cycles complétés (correctifs 3/9)
  et le test « rest » du correctif 10. *Bloqué : un vrai 68030 avec une
  page non identité dont la carte termine le cycle traduit par /BERR —
  l'adresse empilée à SP+$10.*
- [ ] **FMOVE FPn,<ea> du 6888x en format $9 : ce qui reste** (correctif
  16, `CHANGELOG` 2026-11-25 (fourth)). (1) Les lignes `@D23a` jugent le
  cadre format $9 depuis le 2026-11-26 (`CHANGELOG` 2026-11-26 (fifth)) :
  206 sur 448 s'accordent ; les 242 autres échouent ailleurs que sur le
  cadre — cadre IDLE de FSAVE (212 `fpuh`, ligne ci-dessous), Line-F sur
  les bits k inutilisés (14 `fpuraw`), bit U de la page du gestionnaire
  (10), OPERR que l'oracle pose sur un FMOVE.W d'un SNaN (6 `fpu2`,
  tranché pour le manuel, correctif 14). (2) Le MC68882
  reprend l'exception après un gestionnaire sans FSAVE (MC68881UM §7.5.4.2,
  Figure 7-34 — documenté, plus [F]) ; le cœur la prend une fois sur les
  deux FPU. Divergence connue et voulue, à implanter seulement si une
  machine en dépend (garder FSAVE/FRESTORE et l'acquittement cohérents).
  (3) [F] Une exception en attente est-elle signalée à FMOVE FPcr / FMOVEM ?
  MC68881UM §6.4.2.2, §7.4.2.5 et §7.5.1.4-5 disent non ; §6.1 (p. 6-2),
  §6.1.6-7 et §7.5.4.1 (p. 7-32, 68882) disent « la prochaine instruction
  FPU ». Le cœur la prend (comportement de Dirk), pas de changement
  (`CHANGELOG` 2026-11-26 (second)). *Tranche : FDIV.L #0,FP0 (DZ activé)
  puis FMOVE.L FPSR,D0 sur un vrai 68030 + 68881 et + 68882.* (4) [F]
  Trace d'un FMOVE qui prend une exception en milieu d'instruction :
  `execFpuTrap()` efface l'événement, l'instruction n'est pas tracée après
  le RTE ; MC68030UM §8.1.7 ne diffère la trace qu'après une erreur de bus
  ou d'adresse. *Tranche : FMOVE tracé (T1) avec OPERR activé sur un vrai
  68030 + 6888x.*
- [ ] **Cadre IDLE de FSAVE du 68882 contre WinUAE.** Les octets +$04-$07,
  +$28-$33 et +$38-$3B du cadre de 60 octets diffèrent dans chaque vecteur
  `sst68030_fpuh` qui atteint le FSAVE du gestionnaire (dont les 212
  `@D23a`), et dans `fpu2/off seed=941 #1219` (+$38). Lire MC68881UM §6.4.2
  (cadre IDLE, Table 5-8) avant de trancher : défaut du cœur → correctif ;
  lecture de l'oracle → règle ; sinon [F] avec une capture nommée.
- [ ] **FMOVE FPn,<ea> avec des bits inutilisés non nuls dans le champ k
  ou k dynamique** : Line-F sur ce cœur, exécuté par WinUAE (14 vecteurs
  `@D23a` de `sst68030_fpuraw`). Trancher contre MC68881UM §4.
- [ ] **Bit U de la page du gestionnaire d'exception sur 68030** : posé par
  le cœur (lecture du vecteur ou préchargement du gestionnaire), pas par
  WinUAE ($4007 ; 10 vecteurs `@D23a`, d'autres non étiquetés).
- [ ] **Trancher l'ordre de lecture de FMOVEM en EA indirect mémoire à
  extension complète avant un Line-F de direction** (« still open » dans
  `POM68K_VENDOR.md § MC68882 FPU execution`).

### Justesse 68040

Écrites sur le fork, comme ci-dessus : *à requalifier sur le cœur de Dirk*.
Les lignes de cache attendent la décision sur `cache040_test`.

- [ ] **Livrer la trappe de type de donnée des opclasses 000/010 en
  pré-instruction (D30).** M68040UM § 9.7 : postée, prise par l'instruction
  FPU suivante (format $0) ; le fork et l'oracle la prenaient en format $3.
  Le type non supporté (vecteur 55) est sur la liste de Dirk
  (`POM68K_FPU040_DATATYPE`).
- [ ] **[F] OPERR d'un FMOVE d'un SNaN vers B/W/L sur 68040.** MC68040UM
  Table 9-11 (p. 273) ne cite que le NaN non signalant, §9.7.3.2 (p. 274)
  « NAN » ; le cœur garde SNAN + OPERR, non masquables (correctif 7), le
  6888x ne pose plus que SNAN (correctif 14, `CHANGELOG` 2026-11-26). Le
  vecteur pris (SNAN) ne change pas. *Tranche : FPSR après FMOVE.L FP0,D0
  d'un SNaN sur un vrai 68040, via le FPSP.*
- [ ] **[F] Trame FSAVE après l'exception non masquable d'un FMOVE vers
  B/W/L (correctif 7).** Le cœur l'écrit au format instruction non
  implémentée ($4130) avec les champs de MC68040UM Table 9-16 (opclasse 011) ;
  la table cite aussi WBTEMP pour OPERR, que seule la trame busy ($4160)
  possède. Le gestionnaire FPSP du ROM Quadra 605 s'en satisfait
  (`q605_fpsp_moveout_etalon`). *Tranche : le mot de format d'un FSAVE dans
  un gestionnaire OPERR, après FMOVE.L FP0,D0 d'un infini, sur un vrai 68040.*
  Non couverts : la source égale au plus grand entier négatif (§9.7.3.2) et
  le dépassement non masquable (§9.7.4.2).
- [ ] **Trancher FMOVE.P vers Dn (D25) et la valeur de An au moment de la
  trappe de D26.** *Bloqué : FMOVE.P FP0,D0 et FMOVE.P FP0,-(A0){D1} sur un
  vrai 68040.*
- [ ] **Mesurer la phase exacte du remplacement ATC 040 sur matériel.**
  MC68040UM-1993 § 3.3 ne fixe ni la phase de reset, ni le front
  d'incrément, ni le couplage I/D, ni la phase d'installation de PTEST ; à
  comparer au MMU040 de Dirk avec `mmu040_atc_test`. *Bloqué : traces de
  remplacement d'un vrai 68040/68LC040.*
- [ ] **Trancher la frame d'un MOVEP 040 partiellement écrit sur
  matériel.** PC, WB1/WB2/WB3 et octets répétés après RTE, à chaque
  position de faute .W/.L (`CHANGELOG` 2026-11-09, cinquième). *Bloqué :
  capture d'un vrai 68040/68LC040.*
- [ ] **Trancher les erreurs tardives de write-allocate 040.** Terminer une
  écriture dont le remplissage avorte sans exception, sans perdre les
  voisins ni la victime sale (§ 4.6.1) ; capturer une frame réelle pour le
  choix de WB3 et le PC de reprise.
- [ ] **Prouver les buffers simultanés après une faute de poussée 040.**
  WB2 d'une MOVE16 en attente et combinaisons WB2/WB3 (MC68040UM-1993,
  Table 8-6) ; invalidation sur faute de poussée déclenchée par un accès NC
  (§ 7.6.1).
- [ ] **[F] WB1/WB2/WB3 d'une écriture normale fautive sur un vrai
  68040.** MC68040UM-1993 Table 8-6 et §8.4.6.7 : /BERR → WB1 (WB1D aligné
  mémoire, Table 8-5), faute ATC → WB2 ; Moira et WinUAE la mettent en
  WB3. Le gestionnaire SCSI de la ROM (`HALc96Routines.a`, `DoWriteBack`)
  lit chaque WB comme aligné registre et écrit des mots au pseudo-DMA à une
  adresse alignée long : depuis WB1 selon la Table 8-5 il écrirait la
  mauvaise moitié. Pas de changement (`CHANGELOG` 2026-11-26 (third)).
  Terrain réel : les etalons 68040 en mode 24 bits, où logique et physique
  diffèrent. *Bloqué : frame d'un vrai 68040 pour une écriture de mot
  terminée par TEA à A1A0 = 00, et pour une faute ATC.*
- [ ] **Accès mal aligné qui franchit une page : les suites du correctif
  19** (`CHANGELOG` 2026-11-26 (fourth)), chacune seule : (1) les
  points d'arrêt sur données du chemin `readAcross()`/`writeAcross()` ne
  testent que la plage physique de la première page (débogueur seul) ;
  (2) la partie lecture de TAS/CAS/CAS2 n'est pas contrôlée en écriture
  sur la seconde page (`translateAcross<C, false, S>`), alors que
  MC68030UM §8.2.3 et MC68040UM §8.4.6.7 traitent un RMW comme une
  écriture pour la protection ; (3) le bit LK du SSW 68040 n'est jamais
  posé par `completeBusError()`/`translate()` ; (4) l'état de (An)+ /
  -(An) après une faute sur la seconde page (68030 et 68040) n'est pas
  épinglé ; (5) le double accès à la première page de MC68040UM §4.1
  n'est pas modélisé (les deux pages sont traduites d'abord) ; (6) le
  chemin d'écriture 68030 garde l'attribut d'inhibition de cache de la
  première page pour les deux longs. *Bloqué pour (5) : une capture de bus
  d'un accès qui franchit une page sur un vrai 68030 et 68040.*
- [ ] **PTEST dont la propre recherche de table prend une /BERR.** 68030 :
  B et I sans exception (MC68030UM §9.7.4, Table 9-3 ; ligne connue
  « 68030 PTEST level 7 into a /BERR ») ; 68040 : MMUSR = B seul, « all
  other bits are zero » (MC68040UM §3.1, Figure 3-6). La PR #50 (fusionnée, ancien correctif 17) ne
  traite que l'accès (`translate()`), pas les recherches de PTEST et de
  PLOAD (`MMU040::test()`, `MMU030::load()`/`test()`), où la BusError
  s'échappe encore. Ajouter à `tableSearchBusError040` : un second accès à
  la même page faute sur l'entrée ATC non résidente sans nouvelle
  recherche (§3.5).
- [ ] **Fermer la preuve du mode cache actif.** Aucun `sst68040` enregistré
  avec le cache, aucun boot interprète cache actif ; le débogueur lit la RAM
  sous le cache et tout écrivain hôte de RAM invitée est un maître non
  espionné. Hit verrouillé avec CACR.DE désactivé (§ 4.3.3) ; témoins
  MOVE16 sur hit propre/sale (§ 4.3.3).

### Interprète — performance du mode normal

Chaque ligne n'ouvre qu'avec un profil temporel reproductible, mesuré en
ABBA intra-binaire à empreintes identiques. Les profils du fork
(`scratchpad/2026-11-06/INTERP_PROFILE.md`,
`scratchpad/2026-11-07/INTERP_HOT040.md`) ne décrivent plus ce cœur.

- [ ] **Profiler l'interpréteur de Dirk sur les bancs à budget fixe** (LC II,
  Quadra 605, Mac II, Plus) pour ordonner la suite. Les fenêtres de fetch et
  de données que l'interpréteur du fork armait lui-même passaient par la
  couture `pomJit*`, inerte ici : leur retour est l'étape 2 de
  § Phase 2.

*Obsolète :* « Alléger la remise à zéro par instruction du mode 5 »
(`mmuExecuteStart`, fonction du fork, absente de `extern/moira/Moira`) — le
nouveau profil dira si le cœur de Dirk a un équivalent.

### Surface portable

- [ ] **Requalifier `extern/moira/POM68K_SURFACE.md`.** Il décrit ce que le
  cœur du fork exposait et ce que l'hôte lui devait ; sur `main` le cœur est
  celui de Dirk et la couche est `src/MoiraCompat.h`. Le récrire pour ce
  cœur, ou le marquer historique. Restait ouvert sur le fork : la DMA son
  côté Atari (à NeoST, § NeoST).

---

## Phase 2 — Reconstruire le JIT

Ouvre quand la phase 1 est sortie. Le code vient de `0139930a`, famille par
famille ; chaque étape est admise par ses propres gates, réenregistrés
depuis `cmake/pom68k_jit_gates.tsv`. Règles d'admission
(`src/jit/POM68K_JIT.md`, `CLAUDE.md` § JIT policy) : l'interpréteur est
l'oracle ; conformité, stabilité du tier entier et performance mesurée dans
le même processus sont trois admissions indépendantes ; `guestFamilies`
(justesse) ne se déduit jamais d'`autoFamilies` (politique mesurée) ; la
couverture d'opcodes seule ne fait jamais d'un backend natif le défaut. Une
règle 68k commune vit dans l'IR ou le coût partagé, jamais dans un émetteur.

L'admission par étapes est en place (`cmake/pom68k_jit_admitted.tsv`,
`cmake/Pom68kJitAdmission.cmake`, `DEV.md` § 6) : une étape se ferme par les
lignes qu'elle ajoute à cette liste, les gates non admis restent retenus.
Le palier d'une étape se joue par `tools/run_tier.py start --env
POM68K_CPU_ENGINE=jit`, comparé par `diff` au palier interprété du même
arbre (verdict par gate, rapport de temps médian).
**Étape S1 (2026-12-05).** Un build `-DPOM68K_JIT=ON` a le moteur et le
backend `threaded` sur `jit::CpuSeam` (`src/jit/JitCpuSeam.h`), sans rien
ajouter au cœur de Dirk : chaque instruction passe par son `execute()`.
82 gates sur 106 sont admis (`cmake/pom68k_jit_admitted.tsv`). Retenus :
le modèle de cache 68040 (six `jit_program_fuzz_040_*` lancés avec
`--dcache`, les cinq `jit_copyback_*` : S8), la fenêtre 68000
(`jit_lockstep_68000_test` : S2a), les générateurs de code
(`jit_asset_free_lockstep_test`, `jit_backend_parity_test`,
`jit_store_guard_a64_test`, les gates `*_x64_*`/`*_a64_*` : S4) et les
phases de redémarrage 68030 (`jit_restart_write_030_test` : S6) ; leurs
binaires non portés sont hors de `all` (`pom68k_jit_unported_targets`).
Dans un arbre `POM68K_JIT=ON`, `docs_test` échoue par construction
(`STATUS.md` et les workflows décrivent l'arbre par défaut, JIT coupé).
**Étape S2a (2026-12-05), 68000.** Accord du propriétaire pour S2 le
2026-12-05. Le 68000 n'a pas de fenêtre dans le cœur : chaque mot
d'instruction reste un cycle de bus de Dirk, chargé par `Cpu68k::read16`.
Ce qui reste de la fenêtre est dans la carte mémoire, dans tous les
builds : `MacMemory::read16` sert un mot entièrement dans la fenêtre ROM
depuis l'image ROM (−12,9 % sur `jit_bench_plus`, plancher 1,1 %).
`jit_lockstep_68000_test` est admis (83/106) ; l'accroche inerte
`pomJitSetBusStall` est supprimée. Non fait : la même lecture directe sur
le Portable et le PB100 (`PortableMemory`), à mesurer d'abord.
**Étape S2b (2026-12-09), 68040.** Le correctif 21 de la file (20 depuis le
rebase du même jour ; accordé
par le propriétaire le 2026-12-08) rend au cœur une fenêtre de fetch :
après un fetch passé par `translate()` et `read16()`, les mots suivants
de la même page logique viennent de la mémoire que la carte déclare
(`fetchSpan()` → `codeSpan()`), tant que l'époque MMU (`MMU040::epoch`)
et le bit S tiennent ; chaque mot garde son `SYNC(2)`, l'échantillonnage
IPL, la pénalité de port étroit et le pas du compteur de remplacement de
l'ATC. Option `MOIRA_FETCH_WINDOW` (fausse chez Dirk, vraie dans
POM68K) ; armée par `Moira040Cpu` sous les deux moteurs,
`POM68K_JIT_FETCH=0` la coupe ; chaque `jitMapChanged()` des quatre
cartes 68040 la ferme. Preuve : `fetch_window040_test` (sans asset, avec
et sans fenêtre instruction par instruction, 14 cas, 13 mutations
attrapées), et `jit_lockstep_test`, `jit_lockstep_board_test` et les
fuzz 68040 dont la référence tourne désormais sans la fenêtre. Mesure :
`jit_bench` (Quadra 605, 3000 trames, ABBA ×5) −44,3 % sous
l'interpréteur, −45,8 % sous `threaded`, empreinte égale. Aucun gate JIT
nouveau n'est admis (tous l'étaient en S1). Non fait : la sonde ATC seule
de `pomJitProbeCode` (utile quand le moteur fetchera lui-même, S3/S4) ;
les gates `sst68040*`/`cpu_vectors040*` tournent sur un CPU nu, sans la
fenêtre. Paliers complets joués sur x86-64 le 2026-12-09 (interprété et
`POM68K_CPU_ENGINE=jit`), verts. Suite : S2c ou S3.

Le plan par étapes (S0-S8 ; décisions Q1-Q8 du propriétaire le
2026-12-04, § Reprendre ici, point 5) est dans
`scratchpad/2026-11-25/JIT_PLAN.md` : inventaire de la couture du fork
classée (disponible chez Dirk / couche Mac / point d'accroche du cœur), le
contrat de frontière d'instruction de Dirk qui invalide l'IR et les
émetteurs (PC, file `ird`/`irc`, redémarrage, `syncCyclePenalty`), le
68040 en premier, et les décisions à prendre (Q1 : le 68030 face aux caches
de Dirk).

### Fonctionnel d'abord — étapes

- [ ] **1. La couture sur le cœur de Dirk.** Ce que le JIT de `0139930a`
  demandait au cœur : `PomJitLayout`, `pomJitSync`, fenêtres de fetch et de
  données, ATC 040. Hook par hook, décider ce qui peut entrer chez Dirk
  (boucle amont de la phase 1) et ce qui reste dans la couche de POM68K.
- [ ] **2. Les fenêtres de l'interpréteur.** La fenêtre de fetch du 68000
  (`pomJitFetch000` sur `0139930a`, gate `jit_lockstep_68000_test`) que la
  politique garde (`POM68K_JIT.md` § 2.2), puis la fenêtre de fetch des
  030/040 et la fenêtre de données du 68030 ; re-mesurer alors la fenêtre
  de données 040, laissée éteinte sur le fork après une mesure sur l'ancien
  ATC de 32 entrées.
- [ ] **3. Le backend `threaded`**, correct pour toute famille, avec ses
  locksteps et ses gates de conformité (`jit_asset_free_lockstep_test`,
  `cpu_vectors030_jit_test`, `cpu_vectors040_jit_test`, le replay des
  corpus par `sst68030_jit`/`sst68040_jit`, les locksteps de carte).
- [ ] **4. Les backends natifs `a64` puis `x64`**, chacun admis par ses
  locksteps et par la parité (`jit_backend_parity_test`) ; la jambe
  x86-64 se rejoue sur un vrai hôte x86-64, pas seulement sous Rosetta
  (`build-x64-proof`).
- [ ] **5. Rétablir la politique par défaut.** `POM68K_JIT` à `ON`,
  `auto` → `a64` sur AArch64 et `x64` sur x86-64 pour
  68030/68040 ; régénérer
  `cmake/pom68k_jit_gates.tsv` ; rétablir dans `ci.yml` la preuve x86-64 du
  JIT, ses métriques et leur archive, suspendues depuis le 2026-11-23.
- [ ] **6. Le JIT du mode D-cache 040**, après la décision de la phase 1
  sur le modèle de cache 68040 (`cache040_test`).

### JIT justesse et parité des hôtes

Écrites sur `0139930a` ; chacune se requalifie quand son étape revient.

- [ ] **GLUE et Pb030 après le retrait du vidage CACR : les restes.**
  `se30_boot_etalon` perdait 5 % (blocs périmés gardés à travers 826
  changements de carte mémoire, sorties `WindowLost` × 3) ; aucun banc
  GLUE, PowerBook ni IIfx à empreinte.
- [ ] **LC III / IIvx : l'ATC de 22 entrées tourne sous pages de 8 Ko.** Le
  boot LC III refusait 30 M de sondes de fenêtre et 180 M de remplissages du
  TLB de données faute d'entrée ATC (`CHANGELOG` 2026-11-12 (tenth)) ;
  voir si la sonde peut répondre sans entrée (marche en lecture seule, sans
  écrire U/M) sans rompre l'identité avec l'interpréteur.
- [ ] **Tenir une table de parité datée au-delà de `canEmit`.**
  `jit_backend_parity_test` ne balaie que l'encodage. Écarts connus sur
  `0139930a` : côté a64 seul, `POM68K_JIT_REG_CACHE`, `_A64_PACING`,
  `_WATCH_OPCODE`, `_040_LATE_POLL` et `jit_store_guard_a64_test` ; côté
  x64 seul, le lockstep CCR compact ; dans `caps()`, `profitScore68030` (64
  contre 0) et `maxAccessThunk030` (2 contre 1).
- [ ] **Sortir de l'IR la liste d'opcodes propre aux workloads Mac.**
  `exactRequired` est câblé dans `JitIr.h` sur cinq sites LC II et
  Speedometer : un attribut observé à la trace ou une classe d'E/S rendue
  par `dataSpan`.
- [ ] **Hisser la politique d'admission hors des deux émetteurs** (poll
  positionné, transaction JSR 040, admission des accès exacts), dernière
  surface de dérive que les invariants 9 et 10 ne couvrent pas.
- [ ] **Trancher les prototypes éteints et les knobs « chantier » échus.**
  `POM68K_JIT_PACKED_CCR` (+5,8 % sur a64), `_REG_CACHE` (neutre),
  `_EDGE_CELLS` (+0,5 %) : instrument avec gate, ou suppression.
  `_PROFIT_SCORE` est produit de fait par `caps()`, `POM68K_DATA_WINDOW`
  défaut 030 depuis le 2026-09-05 : les reclasser.
- [ ] **Le cache d'instructions 68020 et le JIT.** Le JIT ne modélise pas
  le cache : un 68020 tourne sur l'interpréteur (`POM68K_JIT.md` § 2.1) ; le
  modéliser rendrait l'accélération opt-in au Mac II et au LC.
- [ ] **`MOVE.B (A0),(A1)+` à source périphérique jamais natif sur a64**
  (`CHANGELOG` 2026-11-13) : l'émetteur du `MOVE` à deux EA refuse un coût
  tracé (11, dont 3 cycles d'attente) différent du coût statique (8) avant
  la branche du thunk exact, alors que `runExactSourceMove` l'affirme. À
  trancher : admettre l'attente tracée, ou donner au test un périphérique
  sans attente. Non vérifié : x86-64.
- [ ] **Exécuter les locksteps avec ROM sur un hôte Windows** : `native040` et
  `native030` y sont le choix d'`auto` depuis le 2026-12-30, sur la foi des
  gates sans ROM, du fuzz et du banc de la CI. *Bloqué : hôte Windows.*
- [ ] **Quadra 630 sans firmware Cuda : pas de Finder.** Avec le substitut HLE,
  `q630_boot_etalon` s'arrête sans GDevice (pc $408B9932, SCSI 0), avant comme
  après le 2026-12-30 ; le Quadra 605 et le LC 475 démarrent.

### JIT performance — puis rapide, sur profil temporel

Aucune ligne n'est une lacune de conformité ; chacune n'ouvre qu'avec un
profil temporel reproductible sur le JIT reconstruit et se mesure en ABBA
intra-binaire, empreintes identiques. Ordre de rendement attendu d'après
les profils de `0139930a` (`CHANGELOG` 2026-11-07 (quatorzième), profils du
2026-11-11, (sixth) du 2026-11-12).

- [ ] **Re-référencer les tables de performance des deux hôtes** sur
  l'arbre reconstruit : les empreintes de `POM68K_JIT.md` (M4 du
  2026-08-23, x86-64 du 2026-08-10) n'étaient déjà plus reproductibles.
- [ ] **Le runtime du moteur** (21 % sur le LC II, 14 % sur le Q605 dans
  les profils de `0139930a`) : chaînage direct de blocs ; les sorties « cpu
  flags » et « not compilable » sont les deux autres fuites.
- [ ] **Le code généré lui-même** (22 à 52 % selon le profil) : profil par
  bloc d'abord. Restaient non mesurés : écritures de `pc`/`pc0` devant
  chaque accès mémoire, base du DTLB rematérialisée à chaque accès, `movW`
  sur une constante à moitié basse nulle. Bases épinglées dans `x27`/`x28` :
  a64 seul.
- [ ] **La MMU 030 hors fenêtre de données** (9 % du LC II) : quels accès
  ratent la fenêtre.
- [ ] **Régler dans le dispatcheur un `CHECK_IRQ` sans rien à livrer.**
  Candidat mesuré, non versé (LC II −2,0 à −2,6 %), bloqué par la ligne
  `MOVE.B (A0),(A1)+` de § Phase 2 › JIT justesse.
- [ ] **Décider late-poll comme fonction commune aux deux générateurs.**
  Conforme sur a64 mais −6,3 % sur le seul banc cache actif ; non
  implémentée sur x64. Portage x64 ou décision dans l'IR ; sinon retirer
  `POM68K_JIT_040_LATE_POLL`.
- [ ] **Amener le JIT du mode D-cache 040 dans le budget produit.**
  46,63 s cache actif contre 11,03 s sans sur `0139930a`. Dépend de
  § Phase 1 › Temps (double comptage) et › Justesse 68040.
- [ ] **Ne pas rouvrir l'écart d'admission 68030 sans profil temporel
  neuf.** Seau non supporté plafonné à 1,24 % contre un plancher de 10 ‰ ;
  à re-chiffrer sur le M4. Évidence :
  `scratchpad/2026-09-05/b3probe/ADMISSION_GAP.md`.
- [ ] **Isoler ou amplifier les familles Speedometer avant toute
  promotion.** Profils dominés par le boot ; répéter une famille dans
  l'invité ou échantillonner sa phase seule. Évidence :
  `scratchpad/2026-09-06/a64-m030/SPEEDOMETER_TIME_PROFILE.md`.
- [ ] **Étudier `PFLUSHA` et le retry d'armement seulement après profil.**
  Toute réduction des bumps ou du backoff garde les locksteps 030/040 : le
  moment où une fenêtre s'arme est observable sur 68040.
- [ ] **Nommer le résidu des stores à masque nul, ou retirer la ligne.**
  Vraies collisions de masque de code (`CHANGELOG` 2026-08-21) ;
  spécialisation seulement après profil et preuves identiques.

Déjà mesurés et refusés sur `0139930a`, à ne rouvrir que sur un profil qui
les redemande : fenêtre gardée armée sur les pas à drapeau, fenêtre
plafonnée à la longueur du bloc, `pomJitFetch` forcé en ligne,
`POM68K_JIT_ARM_BACKOFF` (bruit en ABBA), taille du cache de dispatch
(`CHANGELOG` 2026-11-11 à 2026-11-13).

---

## Vitesse — côté hôte POM68K, hors CPU

Indépendant du moteur CPU ; à re-profiler sur l'interpréteur de Dirk, les
parts relevées sur `0139930a` (`CHANGELOG` 2026-11-07 (quatorzième),
profils du 2026-11-11) ne valent plus.

- [ ] **L'interpréteur 68HC05 (Cuda/Egret, 5 à 17 % sur `0139930a`)** :
  code hôte pur, sans effet sur la trace — table de dispatch, `read8`
  inliné.
- [ ] **Ne réveiller à chaque instruction du MCU que ce que le MCU voit —
  la suite** (première moitié : `CHANGELOG` 2026-11-11 (fifth)) :
  - la même recette sur les autres MCU en LLE qui bornent la tranche à
    l'instruction : PG&E (`PgePmu`), M50753 (`Pb030Pmu`, `PortablePmu`),
    65C02 des IOP (`ApplePic`), PIC1654S des Centris — un banc à budget
    fixe d'abord ;
  - les périphériques que personne n'observe entre deux échéances (DAFB,
    lecteurs, pompe CD, ASC, CA1) avancés à l'accès : flush devant chaque
    observateur côté hôte et décision de format de save-state ;
  - les compacts ADB (SE, SE FDHD, Classic), non regroupés tant
    qu'`AdbVia` est resynchronisé dans `tick()` et que son HLE borne à 1 ;
    et la disquette en cours de lecture (IWM non indépendant du
    découpage).
- [ ] **L'audit d'échéance des Centris**, après le PIC1654S de § Phase 1 ›
  Temps.
- [ ] **`Cpu030::catchUp` et `Cpu040::catchUp` hors ligne** : petit, 0,5 %
  du profil du LC II sur `0139930a`, sous le plancher de mesure.

---

## Statut

- **En tête : les deux phases de § Objectif principal** (décision du
  propriétaire, 2026-11-23/24) — la phase 1 d'abord.
- **En parallèle : jalon 2** (le produit prouvé). Jalon 1 clos le 2026-09-16
  (registre complet sur les deux jambes, version 0.2.0) ; paliers B et C
  clos les 2026-09-07/08. Census et preuves datées : `STATUS.md`,
  `CHANGELOG.md`.
- Ordre des jalons 2 → 3 → 4 → 5, décidé le 2026-09-16 : le jalon 2 rend
  chaque suivant vérifiable par quelqu'un d'autre que l'hôte qui l'a
  produit. Chaque section ouvre sur son critère de sortie ; ce qui en est
  déjà atteint est daté au `CHANGELOG`.
- Admission : une nouvelle machine part d'un gate produit réutilisable de
  sa plateforme ; un ajout LLE part d'une trace, d'un observable invité ou
  d'un consommateur réel ; une optimisation dépend d'un profil temporel
  reproductible et se mesure en ABBA intra-binaire à empreintes identiques.
- Une tâche marquée *Bloqué :* nomme la ressource qui la débloque. Une
  tâche qui attend un signal plutôt qu'une ressource vit en § En sommeil.
- Une tâche marquée *À reproduire :* vient de l'audit de lecture du
  2026-11-06 (`CHANGELOG` de ce jour) : le défaut a été lu dans le code,
  jamais exécuté. Son premier pas est le gate qui le montre ; s'il ne se
  montre pas, la ligne sort avec sa réfutation au `CHANGELOG`.
- Une tâche marquée *à requalifier sur le cœur de Dirk* a été écrite sur le
  fork : son premier pas est de vérifier ce que fait le cœur de `main`.

---

## Jalon 2 — Preuve, outillage et dettes de mesure

**Sortie :** chaque fenêtre a un gate ou une passe manuelle datée ; un run
complet publié par la CI sur un runner à assets ; version 0.3.

- [ ] **Preuves de plateforme dues sur le nouveau cœur.** Le rebasage du
  fork (2026-11-20) les avait laissées ouvertes ; elles valent pour le cœur
  de Dirk et nourrissent la sortie de la phase 1 : (1) les paliers ROM
  `m030`/`m040` et les etalons 68000/68020 sur l'hôte AArch64 ; (2) les
  neuf etalons disquette qui se sautent sur l'hôte x86-64 faute d'images
  (`plus_moof_*`, `*_oids_moof_etalon`, `moof_media_state_etalon`,
  `lcii_floppy144_etalon`, `maciifdhd_moof_boot_etalon`,
  `maciifdhd_floppy_boot_etalon`) — à rejouer avec le volume d'assets
  monté ; (3) un build Windows/MSVC (`release.yml` est le seul workflow qui
  le fasse) ; (4) le build Pi et sa passe PGO, dont les chiffres de
  `docs/RASPBERRY_PI.md` datent du fork.
- [ ] **`-Werror` + `POM68K_NATIVE=ON` ne compile pas sous GCC 15.**
  `src/AtalkStack.cpp` (`std::vector::resize` dans `handleAtp`) :
  « writing 16 bytes into a region of size between 1 and 15
  [-Werror=stringop-overflow=] », faux positif de la vectorisation sous
  `-march=native`. Les builds `-Werror` de l'arbre et de la CI ont
  `NATIVE=OFF`, le défaut produit a `NATIVE=ON` sans `-Werror` (vu le
  2026-11-07). Soit un `reserve`/`assign` qui calme l'analyse, soit un
  `-Wno-error=stringop-overflow` ciblé sur le fichier.
- [ ] **Installer un runner auto-hébergé avec les assets.** Rendre le palier
  `full` déclenchable par push et publier `LastTest.log` + le census
  exécutés/soft-skips. *Bloqué : infrastructure/hôte à provisionner.*
- [ ] **Enregistrer la chaîne Retro68 de la copie livrée de l'agent.**
  `share/POM68KDisques.toolchain` dit `unrecorded` : la copie du
  2026-09-14 précède le tampon (`agent_binary_test` ne tient plus que
  l'identité de l'application quand les chaînes diffèrent, depuis le
  2026-11-14). Vérifier depuis le M4 si sa chaîne la reproduit et y écrire
  son tampon ; sinon relivrer depuis une chaîne tamponnée
  (`share/README.md`).
- [ ] **Dater une passe manuelle de « Révéler » (fenêtre DaynaPort).** Le
  bouton lance `open` / `xdg-open` / `explorer`, qu'aucun gate ne peut
  observer. Le reste est couvert par `gui_windows_test`,
  `gui_relaunch_smoke_test`, `q605_afp_rename_etalon` et
  `q605_dayna_driver_etalon` (`CHANGELOG` 2026-09-16/17).
- [ ] **Isoler les étalons DaynaPort concurrents.** Dans `-L "m030|m040"
  -j5` du 2026-11-18, `q605_dayna_rarp_etalon` et
  `q605_dayna_rarp_network_etalon`, lancés côte à côte, sont rouges
  (« RARP automatic mode=0, requests=0 ») ; seuls, verts. La ressource
  partagée reste à nommer (sockets hôtes ? `run/` ?) avant de poser un
  `RESOURCE_LOCK` sur les quatre registrations, comme `afp_live_share`.
- [ ] **Étendre l'oracle invité différentiel aux profils restants.** Seize
  machines ont leur gate `<profil>_prober_oracle_etalon` (`CHANGELOG`
  2026-10-10 (seventh), (eighth), (tenth), 2026-10-13 (sixth)). Restent le
  LC 575 (le `maclc575` de MAME 0.287, « imperfect », s'arrête sur
  « Starting Up »)… : chacun = une branche de `tests/prober_oracle.cpp` et
  son rapport MAME.

---

## Jalon 3 — Services réseau

**Sortie :** session réelle sur bridge externe verte (faite le
2026-09-18), zéro opcode refusé sur les sessions live (fait le 2026-09-19,
Mac OS 8.1 et System 7.0), les deux mécanismes expliqués ou tranchés. Puis
livrer les contrôles produit, et n'ajouter du protocole que sur
consommateur observé (§ En sommeil).

---

## Jalon 4 — Fidélité matérielle et LLE

**Sortie :** un jeu CD avec audio joué de bout en bout (fait le
2026-09-19), la divergence LC II attribuée (faite le 2026-09-18), N profils
sous etalon pixel-accurate (les 39 le 2026-09-26, sur x86-64). Tout ajout
LLE part d'une trace ROM/pilote, d'un observable invité ou d'un consommateur
réel ; une approximation plus large sans preuve n'est pas un gain.

- [ ] **Remplacer le `Disk605.dsk` du M4 par la référence, puis rejouer
  ses six épingles rouges.** Tranché le 2026-10-02 (sixth) : `6ea0c1c7…`,
  épinglé dans `assets.lock`, vert sur x86-64 ; la copie du M4
  (`533a3e30…`) a dérivé. Source : `TEST/pom68K/disks35/ref/`. *Bloqué :
  hôte AArch64.*
- [ ] **Rejouer les épingles WASM sur l'hôte AArch64 et avec la disquette
  System 6.0.8 du Mac II FDHD.** `ctest -L wasm` (2026-10-14 (fourth)) :
  43 des 44 rejeux exécutés sur x86-64, tous égaux aux épingles natives ;
  `wasm_maciifdhd_floppy_boot_etalon` s'abstient faute de l'image ici
  (le gate natif aussi). *Bloqué : hôte AArch64.*
- [ ] **Comparer le bus et les timings V8 à du matériel réel.** IRQ, VBL,
  VIA et mémoire, puis diagnostiquer l'assombrissement après très longue
  exécution. (Le bloc `$50F18038` du Classic II est du bus ouvert, tranché
  le 2026-09-17.)
- [ ] **Synchroniser le SCC sur l'horloge VIA au Centris et au Quadra 700.**
  Fait sur Q605/Q630 (`calibration_040_etalon`), retenu ici. La souris
  morte n'est pas un défaut du PIC : c'est une course de la ROM (`@sendCmd`
  repasse ST 3→0 en 17,8 µs, sous le balayage de 23 µs du PIC), qu'Apple a
  corrigée plus tard, et que notre 040 provoque parce qu'il atteint une
  lecture PRAM 74 µs après l'autopoll contre 379 µs chez MAME (`CHANGELOG`
  2026-10-02). Le défaut sans synchro gagne la même course de 63 cycles :
  il est fragile aussi. Reste à trancher le débit réel du 68LC040 sur ce
  chemin — c'est la calibration de § Phase 1 › Temps — *Bloqué : un chiffre
  matériel (TimeDBRA d'un vrai Centris 650 ou Quadra 700, ou une mesure de
  la fenêtre ST).* Le Quadra 700 n'est pas encore instrumenté. Nouvel
  observable (2026-10-10) : la souris du Quadra 650 de POM68K n'a pas de
  routine de service ADB, de façon déterministe, là où le `macqd650` de
  MAME et le Quadra 800 de POM68K (même carte, même horloge) en ont une —
  non jugé dans `q650_prober_oracle_etalon` en attendant ; à rejouer sur
  le cœur de Dirk.
- [ ] **Display Card 8•24 : écrans monochromes, millions de couleurs,
  second écran.** Sur les écrans Portrait et Two-Page, le dernier
  chargement de CLUT du pilote laisse à zéro le canal bleu que lit le
  balayage mono (le même chez MAME) : écran noir, donc non proposés
  (`DisplayCard824::monitorSupported`). Le mode 24 bits (`$84`) est refusé
  par le pilote sans adressage 32 bits ; aucun disque de référence n'a
  MODE32. La carte remplace Toby au slot 9 ; un second écran (Toby + 8•24)
  demande une GUI multi-écrans. *Bloqué : une capture matérielle ou MAME
  d'un écran mono, un volume avec MODE32.*
- [ ] **Affiner les latences VIA sur les compacts : T1 et l'IACK.** Reste
  la latence écriture T1CH → IFR.T1 (N+1 ici, N+3 chez MAME) et l'IACK
  autovecteur calé sur l'horloge E (`vpa_sync` chez MAME). Chacune attend
  son observable invité, comme T2 et le cycle /VPA ont eu TimeDBRA/TimeSCCDB
  (`compact_timing_etalon`, `CHANGELOG` 2026-09-26).
- [ ] **Améliorer la précision sonore des compacts : la sortie PWM.** Le
  son prend l'octet comme PCM linéaire là où la carte le rend en PWM 1 bit
  dans un intégrateur. (Lecture par ligne faite le 2026-09-27, DAC hôte et
  courbe DFAC/V8 faits.)

---

## Jalon 5 — Nouvelles machines : les portables

**Sortie :** la famille PowerBook boote au Finder avec preuve au-delà du
boot, catalogue et save-state câblés. Les nouveaux contrôleurs sont prouvés
sur le premier profil consommateur avant d'être généralisés ; une ligne
catalogue se mérite par une cellule Finder **plus** le câblage GUI et
save-state.

- [ ] **Étendre les modes vidéo externes des PowerBook 030.** Qualifier
  les autres moniteurs et le miroir logiciel au-delà du RGB 13 pouces
  640×480 (`docs/PB030_BRINGUP.md`, `CHANGELOG` 2026-10-20 (second)).
- [ ] **Étendre NuBus et la vidéo sur slot.** Porter les cartes au-delà du
  Toby Mac II vers IIx/IIcx/IIci et les Quadra concernés.

---

## En sommeil — rouvrir sur déclencheur

Pas du travail à planifier : chaque ligne attend un signal nommé. Quand il
arrive, la tâche remonte dans la section de son jalon.

- [ ] **MacIP : ICMP sortant.** *Rouvrir sur* un hôte dont
  `net.ipv4.ping_group_range` couvre le gid, ou avec `CAP_NET_RAW` (les deux
  hôtes du projet sont à `1 0`, mesuré le 2026-09-18 ; un gate ne pourrait
  que se sauter). Le window scaling TCP attend de même le compteur
  `Status::tcpSynWindowScale` (`macip_gw_test`).
- [ ] **Poser les adresses multicast de zone (`09:00:07:00:00:xx`).** *Rouvrir
  sur* un consommateur EtherTalk : le routeur interne répond UseBroadcast et
  la liste `SET MULTICAST ADDRESS` est acceptée et ignorée (`DaynaPort.h`) ;
  la session bridge du 2026-09-18 ne l'a pas demandée.
- [ ] **Compléter le low tier SCC.** *Rouvrir sur* une machine qui demande
  8530/85C30/ESCC, puis WR9 VIS/NV et DPLL avec gates, en préservant le
  LLAP déjà plus complet que l'oracle MAME.
- [ ] **Étendre les commandes Cuda du Q605/LC 475.** *Rouvrir sur* une trace
  ROM/pilote : timing pin-level 040 et commandes réellement observées.
- [ ] **Revalider l'arithmétique de zones GCR.** *Rouvrir sur* un symptôme ou
  un corpus (la survie des flux hors cadence est faite,
  `SonyDriveFlux.cpp`).
- [ ] **Expliquer la réouverture de la fenêtre de volume à l'insertion.**
  *Rouvrir sur* un consommateur : un Mac réel rouvre les fenêtres qu'un
  volume avait ouvertes à son éjection (état de VOLUME, pas d'hôte).
  Première expérience : éjecter fenêtre racine ouverte, réinsérer l'image
  écrite, regarder si le Finder la rouvre (`lcii_sony_trace --img`, ligne
  « centre white » : 0,65 sans fenêtre, 0,91 avec). Évidence :
  `scratchpad/2026-09-18/floppy/`.

---

## NeoST — la copie du fork et ce qu'on lui doit

Hors du chemin principal : NeoST garde le fork de Moira dont `0139930a` est
la dernière forme POM68K. Ce que NeoST doit faire chez lui (périmètre
TT/Falcon/accélérateurs, `g_cur` et le modèle CPU figé à `M68000`,
save-state versionné pour un `Registers` élargi, C++20, entitlement JIT du
runtime durci macOS) vit dans le `TODO.md` de NeoST.

### Convergence avec la copie NeoST

Le juge commun du 68000 est `sst68000` (ordre et date de chaque cycle bus).

- [ ] **Proposer à NeoST les règles 68000 que le corpus a tranchées.** Sa
  copie garde l'ordre amont que le rang 41 du fork corrige (frame de groupe
  0, RTE/RTR, JSR, CHK, MOVEM.l, écritures et lectures longues) et diffère
  sur l'attente de l'erreur d'adresse, le `SYNC(2)` de l'erreur d'adresse de
  DIVS/DIVU/CMPM/CHK, la sortie anticipée de DIVS en débordement, le
  drapeau Z de la division par zéro, ADDQ/SUBQ.l sur An, FC « data » des
  lectures relatives au PC (tranché programme, `CHANGELOG` 2026-11-21
  (ninth)). Les correctifs 13 et 14 portent l'attente de l'erreur
  d'adresse et la division chez Dirk ;
  la transcription du microcode est le témoin à consulter pour chacune. Le
  harnais `tests/sst68000.cpp` se porte tel quel.
- [ ] **Trancher STOP+8 avant de le porter.** NeoST `993ce5e` puis
  `2fc53a8` (plan : `scratchpad/2026-11-06/neost_backports/`, groupe 8) :
  `stopGraceUntil`, réveil quantifié sur 4 cycles, STOP sans cycle bus. Son
  code final facture 0 cycle au STOP (une IRQ en attente serait prise à +4,
  pas +8) ; le corpus n'a aucun vecteur STOP. *À requalifier sur le cœur de
  Dirk* (sa propre boucle STOP). *Bloqué : un témoin — le microcode, ou une
  mesure.*
- [ ] **Bornes de cycle bus de NeoST.** `willAccessBus` / `didAccessBus`
  (NeoST `ce1cc52`), deux appels par accès bus. *À requalifier sur le cœur
  de Dirk* : il a un `willAccessBus` par opérande derrière
  `MOIRA_REPORT_BUS_ACCESS` (`MoiraConfig.h`), pas de `didAccessBus` ; à
  porter quand NeoST prend ce cœur, pas avant (plan :
  `scratchpad/2026-11-06/neost_backports/`, groupe 3).
- [ ] **Rafraîchir le texte NeoST de `extern/moira/NEOST_VENDOR.md`.** Notre
  copie garde le texte de NeoST du 2026-07-11 ; la sienne a doublé depuis.
  Reprendre ses sections postérieures, ou renvoyer vers elles.
- [ ] **Unifier le softfloat 80 bits avec NeoST.** *À requalifier sur le
  cœur de Dirk* : `extern/softfloat` reste lié à `moira` (`CMakeLists.txt`)
  mais aucun fichier de `extern/moira/Moira` ni de `src/` ne l'inclut plus
  (le FPU de Dirk a sa propre arithmétique) ; décider s'il sort de l'arbre,
  et ce que NeoST garde de son second portage (`src/io/SoftFloat*.hpp` chez
  lui).
- [ ] **Le PowerBook 100 et le Portable gardent la montre au Finder.** Le
  reset 68000 de NeoST `9f20046` est porté et la carte Portable ne dépend
  plus du découpage (`CHANGELOG` 2026-11-11 (thirteenth), 2026-11-12
  (fourteenth), (fifteenth), (seventh)). Reste à comprendre pourquoi le
  Finder laisse la montre sur les deux machines (`InitCursor` puis
  `SetCursor` depuis `$7ABEFA`) — *à requalifier sur le cœur de Dirk* (le
  pointeur du Portable a été ré-épinglé le 2026-11-24, et les épingles des
  deux machines échangées le 2026-12-03 après `aa884b1`). À ne pas reprendre :
  `71b92cc` (retard d'échantillonnage IPL, non tranché côté NeoST).
La question du 68010 interrompu avec une pile impaire vaut aussi pour
NeoST : elle est en § Phase 1 › Socle.

*Obsolètes avec la bascule sur le cœur de Dirk* (le fork n'est plus sur
`main`, il reste à `0139930a`) :
- « Unifier les chemins de fetch du 68000 » (`read<>`, `prefetch`,
  `fullPrefetch`, `pomJitFetch000`) : `pomJitFetch000` n'existe plus dans
  `extern/moira/Moira` ; la fenêtre de fetch 68000 revient en § Phase 2,
  étape 2, et devra alors respecter la même contrainte (pas d'arbitrage de
  bus par cycle).
- « Porter la fenêtre de fetch 68000 vers NeoST, ou la laisser » : même
  raison ; à reconsidérer quand l'étape 2 l'aura reconstruite.
- « Projet Xcode de l'amont » (fichiers du fork `MoiraState.h`,
  `MoiraCache040.h`, `MoiraMmu030Walk.h` absents de `extern/moira/Moira`)
  et « Tenir le Runner de l'amont vert » (il jugeait le fork déposé dans
  l'arbre de Dirk ; `moira_release_test` est retiré) : remplacés par la
  boucle amont de § Phase 1, où chaque PR porte son test `Tests/Unit`.
- « Preuves dues à l'état rebasé » : le rebasage était celui du fork ; ses
  preuves de plateforme encore utiles sont en § Preuve.

Relevé NeoST du 2026-11-13 (NeoST `9db090b`) : rien de nouveau à porter ;
`cc554ef` sans objet ici, `e809c24` et l'espace des lectures relatives au PC
tranchés (`CHANGELOG` 2026-11-21 (ninth)) ; `ea81c29` corrige l'enveloppe
de NeoST, pas Moira — si une enveloppe 68000 gagne un jour un saut d'horloge
sur un CPU arrêté, il devra avancer d'un nombre pair de cycles.

---

## Dépôt — purge GitHub

- [ ] **Faire purger par GitHub les objets inaccessibles.** Le journal
  disque `lc580_ide_boot.img.pomundo`, poussé par erreur le 2026-11-11, est
  retiré de l'historique de `main` (`CHANGELOG` 2026-11-21 (tenth)).
  **Reste au propriétaire** : demander au support GitHub de purger les
  objets désormais inaccessibles — les anciens commits `f9a29795` et
  `c5dc026c` restent servis par SHA tant que GitHub ne les a pas collectés —
  et réaligner les autres clones (`git fetch && git reset --hard
  origin/main`).

---

## Hors jalon

### Mesure sur matériel

- [ ] **Établir la ligne de base POM68K sur un vrai Pi 400**, puis **rejouer
  l'A/B release native/PGO/LTO** (`jit_bench`/`jit_bench_lcii`, budget
  invité fixe, empreintes archivées, `-mtune`/LTO/PGO séparés). Le paquet
  Cortex-A76 est archivé depuis le 2026-09-07. *Bloqué : la carte
  physique.*

### Recherche conditionnelle

- [ ] **Définir puis expérimenter le profil d'accélération non conforme.**
  Critères fonctionnels, défauts par famille, `purity mode` des gates, et
  un opt-in qui ne puisse jamais contaminer l'oracle. Cette voie reste
  derrière la voie conforme (`docs/HLE_OVERLAY.md`, 2026-08-09).
