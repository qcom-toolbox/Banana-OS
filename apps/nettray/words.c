/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The network panel's own words (gui/i18n.h): English, French, German, Italian, Romansh.
 * tools/test_words.py looks for those missing. */
#include "i18n.h"

const i18n_row_t I18N_OWN[] = {
    { "Searching for nearby networks...", "Recherche des réseaux à proximité...", "Netzwerke in der Nähe werden gesucht...", "Ricerca delle reti vicine...", "Tschertgar raits en vischinanza..." },
    { "Disconnect first, or wait for Wi-Fi.", "Déconnectez d'abord, ou attendez le Wi-Fi.", "Zuerst trennen, oder auf das WLAN warten.", "Prima disconnetti, o attendi il Wi-Fi.", "L'emprim deconnectar, u spetgar il Wi-Fi." },
    { "Select a network first.", "Choisissez d'abord un réseau.", "Zuerst ein Netzwerk wählen.", "Scegli prima una rete.", "Tscherni l'emprim ina rait." },
    { "Wait for the scan to finish.", "Attendez la fin de la recherche.", "Das Ende der Suche abwarten.", "Attendi la fine della ricerca.", "Spetga la fin da la tschertga." },
    { "Network list changed. Select it again.", "La liste a changé. Choisissez à nouveau.", "Die Liste hat sich geändert. Neu wählen.", "L'elenco è cambiato. Scegli di nuovo.", "La glista è sa midada. Tscherni danovamain." },
    { "This network's security is unsupported.", "La sécurité de ce réseau n'est pas gérée.", "Die Sicherheit dieses Netzes fehlt noch.", "La sicurezza di questa rete non è gestita.", "La segirezza da questa rait n'è betg sustegnida." },
    { "Could not connect. Check password or scan.", "Échec. Vérifiez le mot de passe.", "Nicht verbunden. Passwort prüfen.", "Non connesso. Controlla la password.", "Betg connectà. Controllescha il pled-clav." },
    { "Connecting; waiting for authentication...", "Connexion, authentification en cours...", "Verbindung, Anmeldung läuft...", "Connessione, autenticazione in corso...", "Connectar, autentificaziun..." },
    { "(hidden)", "(masqué)", "(verborgen)", "(nascosta)", "(zuppà)" },
    { "Select a network.", "Choisissez un réseau.", "Ein Netzwerk wählen.", "Scegli una rete.", "Tscherni ina rait." },
    { "No networks found. Try Scan.", "Aucun réseau trouvé. Cherchez encore.", "Keine Netzwerke gefunden. Neu suchen.", "Nessuna rete trovata. Cerca di nuovo.", "Chattà naginas raits. Tschertga danovamain." },
    { "Connected.", "Connecté.", "Verbunden.", "Connesso.", "Connectà." },
    { "Connection failed or disconnected.", "Connexion échouée ou coupée.", "Nicht verbunden oder getrennt.", "Connessione fallita o interrotta.", "La connexiun n'è betg reussida." },
    { "Other", "Autre", "Andere", "Altra", "Autra" },
    { "Selected: %s", "Choisi : %s", "Gewählt: %s", "Scelta: %s", "Tschernì: %s" },
    { "IPv4 address", "Adresse IPv4", "IPv4-Adresse", "Indirizzo IPv4", "Adressa IPv4" },
    { "Subnet mask", "Masque réseau", "Subnetzmaske", "Maschera", "Mascra da rait" },
    { "Gateway", "Passerelle", "Gateway", "Gateway", "Gateway" },
    { "DNS server", "Serveur DNS", "DNS-Server", "Server DNS", "Server DNS" },
    { "none", "aucun", "keiner", "nessuno", "nagin" },
    { "DHCP (%u h lease)", "DHCP (bail de %u h)", "DHCP (für %u h)", "DHCP (per %u h)", "DHCP (per %u h)" },
    { "set by hand", "réglée à la main", "von Hand gesetzt", "impostato a mano", "definì a maun" },
    { "Address from", "Adresse par", "Adresse von", "Indirizzo da", "Adressa da" },
    { "MAC address", "Adresse MAC", "MAC-Adresse", "Indirizzo MAC", "Adressa MAC" },
    { "Sent / recvd", "Envoyé / reçu", "Ges. / empf.", "Inviati / ric.", "Tramess / ret." },
    { "Disconnected.", "Déconnecté.", "Getrennt.", "Disconnesso.", "Deconnectà." },
    { "Hidden SSID is not supported.", "Les réseaux masqués ne sont pas gérés.", "Verborgene Netze gehen noch nicht.", "Le reti nascoste non sono gestite.", "Raits zuppadas n'èn betg sustegnidas." },
    { "Enter the Wi-Fi password.", "Tapez le mot de passe du Wi-Fi.", "Das WLAN-Passwort eingeben.", "Scrivi la password del Wi-Fi.", "Scriva il pled-clav dal Wi-Fi." },
    { "Open network: no password required.", "Réseau ouvert : pas de mot de passe.", "Offenes Netzwerk: kein Passwort nötig.", "Rete aperta: nessuna password.", "Rait averta: nagin pled-clav." },
    { "authenticating", "authentification", "Anmeldung", "autenticazione", "autentificaziun" },
    { "associating", "association", "Verbindung", "associazione", "associaziun" },
    { "scanning", "recherche", "sucht", "ricerca", "tschertga" },
    { "WPA2 handshake", "échange de clés WPA2", "WPA2-Schlüsseltausch", "scambio di chiavi WPA2", "barat da clavs WPA2" },
    { "connected", "connecté", "verbunden", "connesso", "connectà" },
    { "disconnected", "déconnecté", "getrennt", "disconnesso", "deconnectà" },
    { "%u bytes", "%u octets", "%u Byte", "%u byte", "%u bytes" },
};
const int I18N_OWN_N = (int)(sizeof(I18N_OWN) / sizeof(*I18N_OWN));
