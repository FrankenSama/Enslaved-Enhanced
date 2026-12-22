/* ---------------------------------------------------------------------------
   Enslaved Enhanced - panel UI translations (i18n)
   ---------------------------------------------------------------------------
   Panel-only: the game's own text, menus and subtitles are never changed.
   English source strings are the lookup keys, so a missing or empty entry
   falls back to English. Keep every %-format specifier in each translation.
   Generated/maintained by hand; included by hudgui.cpp inside the anonymous
   namespace. Source file is UTF-8 (built with /utf-8).
   --------------------------------------------------------------------------- */
struct UiLanguage {
    const char* code;
    const char* nativeName;
};

static const UiLanguage kUiLanguages[] = {
    { "en", "English" },
    { "es", "Español" },
    { "fr", "Français" },
    { "de", "Deutsch" },
    { "it", "Italiano" },
    { "pt-BR", "Português (Brasil)" },
};
static const int kUiLanguageCount =
    (int)(sizeof(kUiLanguages) / sizeof(kUiLanguages[0]));

int g_panelLanguage = 0;   /* index into kUiLanguages; 0 = English */

struct UiTranslation {
    const char* key;
    const char* text[kUiLanguageCount - 1];   /* es, fr, de, it, pt-BR */
};

static const UiTranslation kUiTranslations[] = {
    { "Enslaved Enhanced Settings", "Ajustes de Enslaved Enhanced", "Paramètres d'Enslaved Enhanced", "Enslaved Enhanced Einstellungen", "Impostazioni di Enslaved Enhanced", "Configurações do Enslaved Enhanced" },
    { "HUD", "HUD", "HUD", "HUD", "HUD", "HUD" },
    { "Display", "Pantalla", "Affichage", "Anzeige", "Schermo", "Tela" },
    { "Visuals", "Visuales", "Visuels", "Bild", "Grafica", "Visuais" },
    { "Panel", "Panel", "Panneau", "Panel", "Pannello", "Painel" },
    { "Opacity", "Opacidad", "Opacité", "Deckkraft", "Opacità", "Opacidade" },
    { "F10 / Esc closes", "F10 / Esc cierra", "F10 / Échap ferme", "F10 / Esc schließt", "F10 / Esc chiude", "F10 / Esc fecha" },
    { "Close", "Cerrar", "Fermer", "Schließen", "Chiudi", "Fechar" },
    { "32-bit VA:", "VA de 32 bits:", "VA 32 bits :", "32-Bit-VA:", "VA a 32 bit:", "VA de 32 bits:" },
    { "Free Block: %u MiB  |  VRAM: %u MiB free", "Bloque libre: %u MiB  |  VRAM libre: %u MiB", "Bloc libre : %u MiB  |  VRAM libre : %u MiB", "Freier Block: %u MiB  |  VRAM frei: %u MiB", "Blocco libero: %u MiB  |  VRAM libera: %u MiB", "Bloco livre: %u MiB  |  VRAM livre: %u MiB" },
    { "Edits hudscale.ini; the game applies it live.", "Edita hudscale.ini; el juego lo aplica al instante.", "Modifie hudscale.ini ; le jeu l'applique en direct.", "Bearbeitet hudscale.ini; das Spiel übernimmt es sofort.", "Modifica hudscale.ini; il gioco lo applica al volo.", "Edita hudscale.ini; o jogo aplica na hora." },
    { "HUD fixes enabled", "Correcciones del HUD", "Corrections du HUD", "HUD-Korrekturen aktiv", "Correzioni HUD attive", "Correções do HUD ativas" },
    { "Off: the game's original HUD is drawn.", "Desactivado: se dibuja el HUD original del juego.", "Désactivé : le HUD d'origine du jeu est dessiné.", "Aus: Das ursprüngliche HUD des Spiels wird gezeichnet.", "Disattivato: viene disegnato l'HUD originale del gioco.", "Desligado: o HUD original do jogo é desenhado." },
    { "Hide the gameplay HUD", "Ocultar el HUD de juego", "Masquer le HUD en jeu", "Gameplay-HUD ausblenden", "Nascondi l'HUD di gioco", "Ocultar o HUD do jogo" },
    { "Health, ring, orb, prompts and reticle; menus and subtitles stay visible.", "Salud, anillo, orbe, avisos y mira; menús y subtítulos siguen visibles.", "Santé, anneau, orbe, invites et réticule ; menus et sous-titres restent visibles.", "Leben, Ring, Kugel, Hinweise und Fadenkreuz; Menüs und Untertitel bleiben sichtbar.", "Salute, anello, orbe, indicazioni e mirino; menu e sottotitoli restano visibili.", "Vida, anel, orbe, avisos e mira; menus e legendas continuam visíveis." },
    { "Size", "Tamaño", "Taille", "Größe", "Dimensione", "Tamanho" },
    { "Whole HUD %", "HUD completo %", "HUD global %", "Gesamtes HUD %", "HUD completo %", "HUD inteiro %" },
    { "Applies to every element below.", "Se aplica a todos los elementos siguientes.", "S'applique à tous les éléments ci-dessous.", "Gilt für alle Elemente unten.", "Si applica a tutti gli elementi seguenti.", "Aplica-se a todos os elementos abaixo." },
    { "Health & shield bars", "Barras de salud y escudo", "Barres de santé et de bouclier", "Lebens- und Schildleisten", "Barre vita e scudo", "Barras de vida e escudo" },
    { "Glyph size %", "Tamaño del glifo %", "Taille des glyphes %", "Symbolgröße %", "Dimensione glifi %", "Tamanho do glifo %" },
    { "Glyph offset X", "Desplazamiento X glifo", "Décalage X des glyphes", "Symbol-Versatz X", "Offset X glifi", "Deslocamento X do glifo" },
    { "Glyph offset Y", "Desplazamiento Y glifo", "Décalage Y des glyphes", "Symbol-Versatz Y", "Offset Y glifi", "Deslocamento Y do glifo" },
    { "Top-left vitals. The bars follow the HUD size; these are their glyphs.", "Vitales arriba a la izquierda. Las barras siguen el tamaño del HUD; estos son sus glifos.", "Vitalité en haut à gauche. Les barres suivent la taille du HUD ; ce sont leurs glyphes.", "Vitalwerte oben links. Die Leisten folgen der HUD-Größe; dies sind ihre Symbole.", "Vitali in alto a sinistra. Le barre seguono la dimensione dell'HUD; questi sono i glifi.", "Vitais no canto superior esquerdo. As barras seguem o tamanho do HUD; estes são os glifos." },
    { "Trip's Status", "Estado de Trip", "État de Trip", "Trips Status", "Stato di Trip", "Status da Trip" },
    { "Status size %", "Tamaño del estado %", "Taille de l'état %", "Statusgröße %", "Dimensione stato %", "Tamanho do status %" },
    { "Locator ring %", "Anillo localizador %", "Anneau de localisation %", "Ortungsring %", "Anello localizzatore %", "Anel localizador %" },
    { "Ring offset X %", "Desplazamiento X anillo %", "Décalage X anneau %", "Ring-Versatz X %", "Offset X anello %", "Deslocamento X do anel %" },
    { "Ring offset Y %", "Desplazamiento Y anillo %", "Décalage Y anneau %", "Ring-Versatz Y %", "Offset Y anello %", "Deslocamento Y do anel %" },
    { "Command icon %", "Icono de comando %", "Icône de commande %", "Befehlssymbol %", "Icona comando %", "Ícone de comando %" },
    { "Wheel offset X %", "Desplazamiento X rueda %", "Décalage X roue %", "Rad-Versatz X %", "Offset X ruota %", "Deslocamento X da roda %" },
    { "Wheel offset Y %", "Desplazamiento Y rueda %", "Décalage Y roue %", "Rad-Versatz Y %", "Offset Y ruota %", "Deslocamento Y da roda %" },
    { "Bottom-left condition, Decoy ring and EMP meter. Ring and icon offsets are percent of the screen.", "Estado abajo a la izquierda, anillo de señuelo y medidor EMP. Los desplazamientos del anillo e icono son porcentajes de la pantalla.", "État en bas à gauche, anneau de leurre et jauge EMP. Les décalages de l'anneau et des icônes sont des pourcentages de l'écran.", "Zustand unten links, Köder-Ring und EMP-Anzeige. Ring- und Symbol-Versatz sind Prozent des Bildschirms.", "Stato in basso a sinistra, anello esca e misuratore EMP. Gli offset di anello e icone sono percentuali dello schermo.", "Status no canto inferior esquerdo, anel de isca e medidor EMP. Os deslocamentos do anel e dos ícones são porcentagens da tela." },
    { "Orb counter", "Contador de orbes", "Compteur d'orbes", "Kugelzähler", "Contatore di orbi", "Contador de orbes" },
    { "The counter is hidden until you pick an orb up.", "El contador está oculto hasta que recoges un orbe.", "Le compteur est masqué jusqu'à ce que vous ramassiez un orbe.", "Der Zähler ist ausgeblendet, bis du eine Kugel aufnimmst.", "Il contatore è nascosto finché non raccogli un orbe.", "O contador fica oculto até você pegar um orbe." },
    { "Hold the counter on", "Mantener el contador visible", "Garder le compteur affiché", "Zähler dauerhaft anzeigen", "Mantieni visibile il contatore", "Manter o contador visível" },
    { "Shown value", "Valor mostrado", "Valeur affichée", "Angezeigter Wert", "Valore mostrato", "Valor exibido" },
    { "A fixed number, so its text can be placed without waiting for a pickup.", "Un número fijo, para poder colocar su texto sin esperar a recoger uno.", "Un nombre fixe, pour placer son texte sans attendre une collecte.", "Eine feste Zahl, damit der Text ohne Aufsammeln platziert werden kann.", "Un numero fisso, per posizionare il testo senza attendere una raccolta.", "Um número fixo, para posicionar o texto sem esperar por uma coleta." },
    { "Text X", "Texto X", "Texte X", "Text X", "Testo X", "Texto X" },
    { "Text Y", "Texto Y", "Texte Y", "Text Y", "Testo Y", "Texto Y" },
    { "HUD text", "Texto del HUD", "Texte du HUD", "HUD-Text", "Testo HUD", "Texto do HUD" },
    { "HUD text %", "Texto HUD %", "Texte HUD %", "HUD-Text %", "Testo HUD %", "Texto do HUD %" },
    { "UI text %", "Texto de interfaz %", "Texte d'interface %", "UI-Text %", "Testo interfaccia %", "Texto da interface %" },
    { "Plain Canvas text (tips, prompts, orb number) and UI scene text (menus, EXTRAS, tutorial tips).", "Texto plano de Canvas (consejos, avisos, número de orbe) y texto de escena UI (menús, EXTRAS, consejos de tutorial).", "Texte Canvas brut (astuces, invites, nombre d'orbes) et texte de scène UI (menus, EXTRAS, astuces de tutoriel).", "Einfacher Canvas-Text (Tipps, Hinweise, Kugelzahl) und UI-Szenentext (Menüs, EXTRAS, Tutorial-Tipps).", "Testo Canvas semplice (suggerimenti, indicazioni, numero di orbi) e testo di scena UI (menu, EXTRAS, suggerimenti tutorial).", "Texto simples do Canvas (dicas, avisos, número de orbe) e texto de cena da UI (menus, EXTRAS, dicas de tutorial)." },
    { "Subtitles", "Subtítulos", "Sous-titres", "Untertitel", "Sottotitoli", "Legendas" },
    { "Text size %", "Tamaño del texto %", "Taille du texte %", "Textgröße %", "Dimensione testo %", "Tamanho do texto %" },
    { "Centre shift", "Desplazamiento central", "Décalage central", "Mittenversatz", "Spostamento centrale", "Deslocamento central" },
    { "Font", "Fuente", "Police", "Schriftart", "Carattere", "Fonte" },
    { "Game default", "Predeterminada del juego", "Par défaut du jeu", "Spielstandard", "Predefinito del gioco", "Padrão do jogo" },
    { "Could not save the font choice; see the log.", "No se pudo guardar la fuente; consulta el registro.", "Impossible d'enregistrer la police ; voir le journal.", "Schriftart konnte nicht gespeichert werden; siehe Log.", "Impossibile salvare il carattere; vedi il registro.", "Não foi possível salvar a fonte; veja o log." },
    { "Applies on the next launch; the size is live.", "Se aplica en el próximo inicio; el tamaño es en vivo.", "S'applique au prochain lancement ; la taille est en direct.", "Gilt beim nächsten Start; die Größe ist live.", "Si applica al prossimo avvio; la dimensione è in tempo reale.", "Aplica-se na próxima inicialização; o tamanho é ao vivo." },
    { "Font choice: hudscale not ready yet.", "Fuente: hudscale aún no está listo.", "Police : hudscale n'est pas encore prêt.", "Schriftart: hudscale ist noch nicht bereit.", "Carattere: hudscale non è ancora pronto.", "Fonte: o hudscale ainda não está pronto." },
    { "Reset HUD to established defaults", "Restablecer HUD a los valores predeterminados", "Réinitialiser le HUD aux valeurs par défaut", "HUD auf festgelegte Standardwerte zurücksetzen", "Ripristina HUD ai valori predefiniti", "Redefinir HUD para os padrões estabelecidos" },
    { "92% HUD, bars 68/-3/-7, status 81, ring 70, offset -12/-19, icon 138 at 800p (300 otherwise), UI text 100.", "HUD 92%, barras 68/-3/-7, estado 81, anillo 70, desplazamiento -12/-19, icono 138 a 800p (300 en el resto), texto UI 100%.", "HUD 92 %, barres 68/-3/-7, état 81, anneau 70, décalage -12/-19, icône 138 en 800p (300 sinon), texte UI 100 %.", "HUD 92 %, Leisten 68/-3/-7, Status 81, Ring 70, Versatz -12/-19, Symbol 138 bei 800p (sonst 300), UI-Text 100 %.", "HUD 92%, barre 68/-3/-7, stato 81, anello 70, offset -12/-19, icona 138 a 800p (300 altrimenti), testo UI 100%.", "HUD 92%, barras 68/-3/-7, status 81, anel 70, deslocamento -12/-19, ícone 138 em 800p (300 caso contrário), texto da UI 100%." },
    { "Changes are saved to display.ini and apply on the next launch. Press Save before quitting.", "Los cambios se guardan en display.ini y se aplican en el próximo inicio. Pulsa Guardar antes de salir.", "Les modifications sont enregistrées dans display.ini et s'appliquent au prochain lancement. Appuyez sur Enregistrer avant de quitter.", "Änderungen werden in display.ini gespeichert und gelten beim nächsten Start. Vor dem Beenden auf Speichern drücken.", "Le modifiche vengono salvate in display.ini e si applicano al prossimo avvio. Premi Salva prima di uscire.", "As alterações são salvas em display.ini e aplicadas na próxima inicialização. Clique em Salvar antes de sair." },
    { "Manage the game's display", "Gestionar la pantalla del juego", "Gérer l'affichage du jeu", "Anzeige des Spiels verwalten", "Gestisci lo schermo del gioco", "Gerenciar a tela do jogo" },
    { "Off: the game's own display options are in charge.", "Desactivado: mandan las opciones de pantalla propias del juego.", "Désactivé : les options d'affichage du jeu reprennent la main.", "Aus: Die eigenen Anzeigeoptionen des Spiels übernehmen.", "Disattivato: valgono le opzioni schermo del gioco.", "Desligado: as opções de tela do próprio jogo assumem o controle." },
    { "Match my monitor on startup", "Ajustar a mi monitor al iniciar", "Adapter à mon écran au démarrage", "Beim Start an meinen Monitor anpassen", "Adatta al mio monitor all'avvio", "Ajustar ao meu monitor ao iniciar" },
    { "Picks the 16:9, 16:10 or 21:9 preset that matches the primary monitor's current mode at the next launch.", "Elige el ajuste 16:9, 16:10 o 21:9 que coincide con el modo actual del monitor principal en el próximo inicio.", "Choisit le préréglage 16:9, 16:10 ou 21:9 correspondant au mode actuel de l'écran principal au prochain lancement.", "Wählt beim nächsten Start die Voreinstellung 16:9, 16:10 oder 21:9 passend zum aktuellen Modus des Hauptmonitors.", "Sceglie il preset 16:9, 16:10 o 21:9 corrispondente alla modalità attuale del monitor principale al prossimo avvio.", "Escolhe o ajuste 16:9, 16:10 ou 21:9 que corresponde ao modo atual do monitor principal na próxima inicialização." },
    { "Resolution", "Resolución", "Résolution", "Auflösung", "Risoluzione", "Resolução" },
    { "16:9 presets", "Ajustes 16:9", "Préréglages 16:9", "16:9-Voreinstellungen", "Preset 16:9", "Predefinições 16:9" },
    { "16:10 presets", "Ajustes 16:10", "Préréglages 16:10", "16:10-Voreinstellungen", "Preset 16:10", "Predefinições 16:10" },
    { "21:9 presets", "Ajustes 21:9", "Préréglages 21:9", "21:9-Voreinstellungen", "Preset 21:9", "Predefinições 21:9" },
    { "0 x 0 = the game's choice. With a gamepad, focus a field and press left/right to adjust it; A edits the number.", "0 x 0 = elección del juego. Con mando, enfoca un campo y pulsa izquierda/derecha para ajustarlo; A edita el número.", "0 x 0 = choix du jeu. À la manette, sélectionnez un champ et appuyez sur gauche/droite pour l'ajuster ; A modifie le nombre.", "0 x 0 = Wahl des Spiels. Mit Gamepad ein Feld fokussieren und mit Links/Rechts anpassen; A bearbeitet die Zahl.", "0 x 0 = scelta del gioco. Con il controller, seleziona un campo e premi sinistra/destra per regolarlo; A modifica il numero.", "0 x 0 = escolha do jogo. Com controle, foque um campo e pressione esquerda/direita para ajustar; A edita o número." },
    { "Save display settings", "Guardar ajustes de pantalla", "Enregistrer l'affichage", "Anzeigeeinstellungen speichern", "Salva impostazioni schermo", "Salvar configurações de tela" },
    { "Saved. The matching monitor preset will be chosen at the next launch.", "Guardado. El ajuste de monitor correspondiente se elegirá en el próximo inicio.", "Enregistré. Le préréglage d'écran correspondant sera choisi au prochain lancement.", "Gespeichert. Die passende Monitor-Voreinstellung wird beim nächsten Start gewählt.", "Salvato. Il preset del monitor corrispondente verrà scelto al prossimo avvio.", "Salvo. O ajuste de monitor correspondente será escolhido na próxima inicialização." },
    { "Saved. Restart the game to apply %dx%d.", "Guardado. Reinicia el juego para aplicar %dx%d.", "Enregistré. Redémarrez le jeu pour appliquer %dx%d.", "Gespeichert. Spiel neu starten, um %dx%d anzuwenden.", "Salvato. Riavvia il gioco per applicare %dx%d.", "Salvo. Reinicie o jogo para aplicar %dx%d." },
    { "Now: %ux%u %s", "Ahora: %ux%u %s", "Actuel : %ux%u %s", "Jetzt: %ux%u %s", "Ora: %ux%u %s", "Agora: %ux%u %s" },
    { "windowed", "ventana", "fenêtré", "Fenster", "finestra", "janela" },
    { "fullscreen", "pantalla completa", "plein écran", "Vollbild", "schermo intero", "tela cheia" },
    { "Desktop: %ux%u @%u Hz", "Escritorio: %ux%u @%u Hz", "Bureau : %ux%u @%u Hz", "Desktop: %ux%u @%u Hz", "Desktop: %ux%u @%u Hz", "Área de trabalho: %ux%u @%u Hz" },
    { "Width", "Ancho", "Largeur", "Breite", "Larghezza", "Largura" },
    { "Height", "Alto", "Hauteur", "Höhe", "Altezza", "Altura" },
    { "Window", "Ventana", "Fenêtre", "Fenster", "Finestra", "Janela" },
    { "As the game asked", "Como lo pide el juego", "Comme demandé par le jeu", "Wie vom Spiel gewünscht", "Come richiesto dal gioco", "Como o jogo pediu" },
    { "Borderless", "Sin bordes", "Sans bordure", "Randlos", "Senza bordi", "Sem bordas" },
    { "Windowed", "Ventana", "Fenêtré", "Fenster", "Finestra", "Janela" },
    { "Fullscreen", "Pantalla completa", "Plein écran", "Vollbild", "Schermo intero", "Tela cheia" },
    { "Window Mode", "Modo de ventana", "Mode de fenêtre", "Fenstermodus", "Modalità finestra", "Modo de janela" },
    { "Uses the patch's swap interval.", "Usa el intervalo de intercambio del parche.", "Utilise l'intervalle de présentation du patch.", "Verwendet das Swap-Intervall des Patches.", "Usa l'intervallo di scambio della patch.", "Usa o intervalo de troca do patch." },
    { "Frame rate", "Fotogramas por segundo", "Fréquence d'images", "Bildrate", "Frequenza fotogrammi", "Taxa de quadros" },
    { "Applies immediately.", "Se aplica al instante.", "S'applique immédiatement.", "Gilt sofort.", "Si applica subito.", "Aplica-se imediatamente." },
    { "Lock frame rate", "Bloquear tasa de fotogramas", "Limiter la fréquence d'images", "Bildrate begrenzen", "Blocca frequenza fotogrammi", "Limitar taxa de quadros" },
    { "Target FPS", "FPS objetivo", "FPS cible", "Ziel-FPS", "FPS obiettivo", "FPS alvo" },
    { "30-300 FPS. The Chapter 13 softlock guard uses 60 FPS while it is armed, then returns to this setting.", "30-300 FPS. La protección contra bloqueos del capítulo 13 usa 60 FPS mientras está activa y luego vuelve a este valor.", "30-300 FPS. La protection anti-blocage du chapitre 13 utilise 60 FPS lorsqu'elle est armée, puis revient à ce réglage.", "30-300 FPS. Die Softlock-Sicherung für Kapitel 13 nutzt 60 FPS, solange sie aktiv ist, und kehrt dann zu diesem Wert zurück.", "30-300 FPS. La protezione anti-blocco del capitolo 13 usa 60 FPS quando è attiva, poi torna a questa impostazione.", "30-300 FPS. A proteção contra travamento do capítulo 13 usa 60 FPS enquanto está armada e depois volta a este valor." },
    { "Restart the game to apply. The game's RESOLUTION row stays inert while this is on.", "Reinicia el juego para aplicar. La fila RESOLUTION del juego sigue inerte mientras esté activado.", "Redémarrez le jeu pour appliquer. La ligne RESOLUTION du jeu reste inerte tant que c'est activé.", "Spiel neu starten, um es anzuwenden. Die RESOLUTION-Zeile des Spiels bleibt dabei wirkungslos.", "Riavvia il gioco per applicare. La riga RESOLUTION del gioco resta inerte finché è attivo.", "Reinicie o jogo para aplicar. A linha RESOLUTION do jogo continua inerte enquanto isto estiver ativo." },
    { "GT7 tonemap", "Tonemap GT7", "Tonemap GT7", "GT7-Tonemap", "Tonemap GT7", "Tonemap GT7" },
    { "Enable GT7 tonemap", "Activar tonemap GT7", "Activer le tonemap GT7", "GT7-Tonemap aktivieren", "Attiva tonemap GT7", "Ativar tonemap GT7" },
    { "GT7 strength", "Intensidad GT7", "Force GT7", "GT7-Stärke", "Intensità GT7", "Força do GT7" },
    { "Saturation", "Saturación", "Saturation", "Sättigung", "Saturazione", "Saturação" },
    { "Supersampling", "Supersampling", "Supersampling", "Supersampling", "Supersampling", "Supersampling" },
    { "Supersampling (% pixels)", "Supersampling (% píxeles)", "Supersampling (% pixels)", "Supersampling (% Pixel)", "Supersampling (% pixel)", "Supersampling (% pixels)" },
    { "Renders above the window, then downsamples. 100%% = off. Current linear scale: %.2fx. Applies on the next level load or reset.", "Renderiza por encima de la ventana y luego reduce. 100%% = desactivado. Escala lineal actual: %.2fx. Se aplica en la próxima carga de nivel o reinicio.", "Rend au-dessus de la fenêtre, puis réduit. 100%% = désactivé. Échelle linéaire actuelle : %.2fx. S'applique au prochain chargement de niveau ou redémarrage.", "Rendert über dem Fenster und skaliert dann herunter. 100%% = aus. Aktueller linearer Faktor: %.2fx. Gilt beim nächsten Level-Laden oder Neustart.", "Esegue il rendering sopra la finestra, poi riduce. 100%% = disattivato. Scala lineare attuale: %.2fx. Si applica al prossimo caricamento del livello o riavvio.", "Renderiza acima da janela e depois reduz. 100%% = desligado. Escala linear atual: %.2fx. Aplica-se no próximo carregamento de nível ou reinício." },
    { "Bloom", "Bloom", "Bloom", "Bloom", "Bloom", "Bloom" },
    { "Enable Bloom", "Activar Bloom", "Activer le Bloom", "Bloom aktivieren", "Attiva Bloom", "Ativar Bloom" },
    { "Texture", "Textura", "Texture", "Textur", "Texture", "Textura" },
    { "Texture LOD bias", "Sesgo LOD de textura", "Biais LOD des textures", "Textur-LOD-Bias", "Bias LOD texture", "Viés de LOD de textura" },
    { "Negative values sample higher-resolution mips for sharper textures; 0 = the game's default.", "Los valores negativos muestrean mips de mayor resolución para texturas más nítidas; 0 = valor predeterminado del juego.", "Les valeurs négatives échantillonnent des mips de plus haute résolution pour des textures plus nettes ; 0 = valeur par défaut du jeu.", "Negative Werte sampeln Mips mit höherer Auflösung für schärfere Texturen; 0 = Spielstandard.", "I valori negativi campionano mip a risoluzione più alta per texture più nitide; 0 = predefinito del gioco.", "Valores negativos amostram mips de maior resolução para texturas mais nítidas; 0 = padrão do jogo." },
    { "Models", "Modelos", "Modèles", "Modelle", "Modelli", "Modelos" },
    { "Model LOD bias", "Sesgo LOD de modelos", "Biais LOD des modèles", "Modell-LOD-Bias", "Bias LOD modelli", "Viés de LOD de modelos" },
    { "Negative values keep higher-detail model LODs at longer distances (up to 8x at -3); positive values switch to lower-detail LODs sooner (down to 1/8 at +3). 0 = the game's default. Applies to models with multiple LODs.", "Los valores negativos mantienen LOD de mayor detalle a mayores distancias (hasta 8x con -3); los positivos cambian antes a LOD de menor detalle (hasta 1/8 con +3). 0 = predeterminado del juego. Se aplica a modelos con varios LOD.", "Les valeurs négatives conservent les LOD plus détaillés à de plus longues distances (jusqu'à 8x à -3) ; les valeurs positives passent plus tôt aux LOD moins détaillés (jusqu'à 1/8 à +3). 0 = valeur par défaut du jeu. S'applique aux modèles à plusieurs LOD.", "Negative Werte halten detailliertere Modell-LODs über größere Entfernungen (bis 8x bei -3); positive Werte wechseln früher zu weniger detaillierten LODs (bis 1/8 bei +3). 0 = Spielstandard. Gilt für Modelle mit mehreren LODs.", "I valori negativi mantengono LOD più dettagliati a distanze maggiori (fino a 8x a -3); i valori positivi passano prima a LOD meno dettagliati (fino a 1/8 a +3). 0 = predefinito del gioco. Si applica ai modelli con più LOD.", "Valores negativos mantêm LODs mais detalhados a distâncias maiores (até 8x em -3); valores positivos trocam mais cedo para LODs menos detalhados (até 1/8 em +3). 0 = padrão do jogo. Aplica-se a modelos com vários LODs." },
    { "Reset category to defaults", "Restablecer categoría", "Réinitialiser la catégorie", "Kategorie zurücksetzen", "Ripristina categoria", "Redefinir categoria" },
    { "Panel size %", "Tamaño del panel %", "Taille du panneau %", "Panelgröße %", "Dimensione pannello %", "Tamanho do painel %" },
    { "100% = the same panel size at every resolution; the layout scales with the render height.", "100% = el mismo tamaño de panel en todas las resoluciones; el diseño escala con la altura de render.", "100% = même taille de panneau à toutes les résolutions ; la mise en page s'adapte à la hauteur de rendu.", "100% = gleiche Panelgröße bei jeder Auflösung; das Layout skaliert mit der Renderhöhe.", "100% = stessa dimensione del pannello a ogni risoluzione; il layout scala con l'altezza di rendering.", "100% = mesmo tamanho de painel em todas as resoluções; o layout escala com a altura de renderização." },
    { "Stats box while closed", "Recuadro de estadísticas al cerrar", "Boîte de stats fermée", "Statistikbox bei geschlossen", "Riquadro statistiche chiuso", "Caixa de estatísticas fechada" },
    { "Top-right box: FPS and frame time, 32-bit address space, largest free block and free VRAM. It is always shown while this panel is open.", "Recuadro superior derecho: FPS y tiempo de fotograma, espacio de direcciones de 32 bits, mayor bloque libre y VRAM libre. Siempre se muestra con este panel abierto.", "Boîte en haut à droite : FPS et temps d'image, espace d'adressage 32 bits, plus grand bloc libre et VRAM libre. Toujours affichée quand ce panneau est ouvert.", "Box oben rechts: FPS und Framezeit, 32-Bit-Adressraum, größter freier Block und freier VRAM. Wird bei geöffnetem Panel immer angezeigt.", "Riquadro in alto a destra: FPS e tempo per fotogramma, spazio di indirizzi a 32 bit, blocco libero più grande e VRAM libera. È sempre visibile con questo pannello aperto.", "Caixa no canto superior direito: FPS e tempo de quadro, espaço de endereços de 32 bits, maior bloco livre e VRAM livre. Sempre exibida enquanto este painel estiver aberto." },
    { "Troubleshooting", "Solución de problemas", "Dépannage", "Fehlerbehebung", "Risoluzione problemi", "Solução de problemas" },
    { "Open log folder", "Abrir carpeta de registro", "Ouvrir le dossier des journaux", "Log-Ordner öffnen", "Apri cartella log", "Abrir pasta de log" },
    { "Copy log path", "Copiar ruta del registro", "Copier le chemin du journal", "Log-Pfad kopieren", "Copia percorso log", "Copiar caminho do log" },
    { "Attach EnslavedEnhanced.log and its .previous.log.", "Adjunta EnslavedEnhanced.log y su .previous.log.", "Joignez EnslavedEnhanced.log et son .previous.log.", "EnslavedEnhanced.log und die .previous.log beilegen.", "Allega EnslavedEnhanced.log e il relativo .previous.log.", "Anexe EnslavedEnhanced.log e seu .previous.log." },
    { "F10 opens and closes this panel; Esc, B or Start closes it. Hold L3+R3 to open or close it with a gamepad.", "F10 abre y cierra este panel; Esc, B o Start lo cierra. Mantén L3+R3 para abrirlo o cerrarlo con mando.", "F10 ouvre et ferme ce panneau ; Échap, B ou Start le ferme. Maintenez L3+R3 pour l'ouvrir ou le fermer à la manette.", "F10 öffnet und schließt dieses Panel; Esc, B oder Start schließt es. L3+R3 halten, um es mit dem Gamepad zu öffnen oder zu schließen.", "F10 apre e chiude questo pannello; Esc, B o Start lo chiude. Tieni premuti L3+R3 per aprirlo o chiuderlo con il controller.", "F10 abre e fecha este painel; Esc, B ou Start fecha. Segure L3+R3 para abrir ou fechar com o controle." },
    { "Gamepad: D-pad or left stick moves, A toggles buttons or tweaks sliders, left/right adjusts, LB/RB switches page.", "Mando: cruceta o stick izquierdo mueve, A alterna botones o ajusta deslizadores, izquierda/derecha ajusta, LB/RB cambia de página.", "Manette : croix ou stick gauche déplace, A bascule les boutons ou règle les curseurs, gauche/droite ajuste, LB/RB change de page.", "Gamepad: Steuerkreuz oder linker Stick bewegt, A schaltet Schalter um oder stellt Regler ein, Links/Rechts justiert, LB/RB wechselt die Seite.", "Controller: croce direzionale o stick sinistro sposta, A attiva i pulsanti o regola i cursori, sinistra/destra regola, LB/RB cambia pagina.", "Controle: direcional ou analógico esquerdo move, A alterna botões ou ajusta controles deslizantes, esquerda/direita ajusta, LB/RB troca de página." },
    { "On a slider: A starts adjusting with left/right (hold LB/RB for slow/fast); A confirms, B reverts.", "En un deslizador: A empieza a ajustar con izquierda/derecha (mantén LB/RB para lento/rápido); A confirma, B revierte.", "Sur un curseur : A commence le réglage avec gauche/droite (maintenez LB/RB pour lent/rapide) ; A valide, B annule.", "Bei einem Regler: A startet das Einstellen mit Links/Rechts (LB/RB halten für langsam/schnell); A bestätigt, B verwirft.", "Su un cursore: A inizia la regolazione con sinistra/destra (tieni premuti LB/RB per lento/veloce); A conferma, B annulla.", "Em um controle deslizante: A começa a ajustar com esquerda/direita (segure LB/RB para lento/rápido); A confirma, B reverte." },
    { "Language", "Idioma", "Langue", "Sprache", "Lingua", "Idioma" },
    { "Panel language", "Idioma del panel", "Langue du panneau", "Panel-Sprache", "Lingua del pannello", "Idioma do painel" },
    { "Automatic (Windows language)", "Automático (idioma de Windows)", "Automatique (langue de Windows)", "Automatisch (Windows-Sprache)", "Automatico (lingua di Windows)", "Automático (idioma do Windows)" },
    { "The panel language only; the game's own text and subtitles are not changed.", "Solo el idioma del panel; el texto y los subtítulos del juego no cambian.", "Uniquement la langue du panneau ; le texte et les sous-titres du jeu ne changent pas.", "Nur die Panel-Sprache; Text und Untertitel des Spiels bleiben unverändert.", "Solo la lingua del pannello; testo e sottotitoli del gioco non cambiano.", "Apenas o idioma do painel; textos e legendas do jogo não são alterados." },
    { "Updates", "Actualizaciones", "Mises à jour", "Updates", "Aggiornamenti", "Atualizações" },
    { "Installed version: %s", "Versión instalada: %s", "Version installée : %s", "Installierte Version: %s", "Versione installata: %s", "Versão instalada: %s" },
    { "Check for updates", "Buscar actualizaciones", "Rechercher des mises à jour", "Nach Updates suchen", "Cerca aggiornamenti", "Verificar atualizações" },
    { "Checking for updates...", "Buscando actualizaciones...", "Recherche de mises à jour...", "Suche nach Updates...", "Ricerca aggiornamenti...", "Verificando atualizações..." },
    { "No newer release found (latest on GitHub: %s).", "No hay versiones más recientes (última en GitHub: %s).", "Aucune version plus récente (dernière sur GitHub : %s).", "Keine neuere Version gefunden (neueste auf GitHub: %s).", "Nessuna versione più recente (ultima su GitHub: %s).", "Nenhuma versão mais recente encontrada (última no GitHub: %s)." },
    { "Update available: %s (you have v%s).", "Actualización disponible: %s (tienes la v%s).", "Mise à jour disponible : %s (vous avez la v%s).", "Update verfügbar: %s (du hast v%s).", "Aggiornamento disponibile: %s (hai la v%s).", "Atualização disponível: %s (você tem a v%s)." },
    { "Open release page", "Abrir página de la versión", "Ouvrir la page de la version", "Release-Seite öffnen", "Apri pagina della versione", "Abrir página da versão" },
    { "Could not check for updates: %s", "No se pudieron buscar actualizaciones: %s", "Impossible de rechercher les mises à jour : %s", "Updates konnten nicht geprüft werden: %s", "Impossibile cercare aggiornamenti: %s", "Não foi possível verificar atualizações: %s" },
    { "Checks GitHub for a newer release. Requires an internet connection.", "Comprueba en GitHub si hay una versión más reciente. Requiere conexión a internet.", "Vérifie sur GitHub s'il existe une version plus récente. Nécessite une connexion Internet.", "Prüft auf GitHub, ob eine neuere Version vorliegt. Benötigt eine Internetverbindung.", "Controlla su GitHub se esiste una versione più recente. Richiede una connessione a Internet.", "Verifica no GitHub se há uma versão mais recente. Requer conexão com a internet." },
};

/* Returns the translation for `key` in the active panel language, or the
   English key itself when the language is English or the entry is empty. */
const char* Tr(const char* key) {
    if (!key || g_panelLanguage <= 0) {
        return key ? key : "";
    }
    if (g_panelLanguage >= kUiLanguageCount) {
        return key;
    }
    for (const UiTranslation& entry : kUiTranslations) {
        if (strcmp(entry.key, key) == 0) {
            const char* text = entry.text[g_panelLanguage - 1];
            return (text && text[0]) ? text : key;
        }
    }
    return key;
}

int FindUiLanguageByCode(const char* code) {
    if (!code || !code[0]) {
        return -1;
    }
    for (int i = 0; i < kUiLanguageCount; ++i) {
        if (_stricmp(kUiLanguages[i].code, code) == 0) {
            return i;
        }
    }
    return -1;
}

/* Automatic language picks the closest shipped language for the Windows
   display language; anything unsupported falls back to English. */
int DetectUiLanguage() {
    const LANGID id = GetUserDefaultUILanguage();
    switch (PRIMARYLANGID(id)) {
    case LANG_SPANISH:
        return FindUiLanguageByCode("es");
    case LANG_FRENCH:
        return FindUiLanguageByCode("fr");
    case LANG_GERMAN:
        return FindUiLanguageByCode("de");
    case LANG_ITALIAN:
        return FindUiLanguageByCode("it");
    case LANG_PORTUGUESE:
        return FindUiLanguageByCode("pt-BR");
    default:
        return 0;
    }
}

/* Resolves a hudgui.ini [Panel] Language value (auto / en / es / fr / de /
   it / pt-BR) to a language index. Unknown values behave like auto. */
int ResolveUiLanguage(const char* setting) {
    if (setting && setting[0] && _stricmp(setting, "auto") != 0) {
        const int found = FindUiLanguageByCode(setting);
        if (found >= 0) {
            return found;
        }
    }
    return DetectUiLanguage();
}

