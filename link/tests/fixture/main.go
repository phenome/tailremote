// Offline Docker fixture only. All three DNS names resolve to loopback.
package main

import (
	"fmt"
	"log"
	"net/http"

	"tailscale.com/derp/derpserver"
	"tailscale.com/types/key"
	"tailscale.com/types/logger"
)

func main() {
	d := derpserver.New(key.NewNode(), logger.Discard)
	defer d.Close()
	http.Handle("derp1.ipn.dev/", derpserver.AddWebSocketSupport(d, derpserver.Handler(d)))
	http.HandleFunc("tailcat.dev/derpmap.json", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Access-Control-Allow-Origin", "https://phenome.github.io")
		w.Header().Set("Access-Control-Allow-Headers", "Tailcat-Mode")
		w.Header().Set("Content-Type", "application/json")
		fmt.Fprint(w, `{"Regions":{"1":{"RegionID":1,"RegionCode":"lab","Nodes":[{"Name":"1a","RegionID":1,"HostName":"derp1.ipn.dev","IPv4":"127.0.0.1","IPv6":"none","STUNPort":-1}]}}}`)
	})
	http.Handle("phenome.github.io/tailremote/", http.StripPrefix("/tailremote/", http.FileServer(http.Dir("viewer"))))
	log.Fatal(http.ListenAndServeTLS("127.0.0.1:443", "cert.pem", "key.pem", nil))
}
