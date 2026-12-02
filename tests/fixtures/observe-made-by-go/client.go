// A Go client for the made-by fixture: orders over plain HTTP, invoices over HTTPS, all through
// net/http's client, which writes each request from its connection's own goroutine (none of these
// functions is on the stack then: made-by joins the write to the stack at persistConn.roundTrip).
package main

import (
	"bytes"
	"crypto/tls"
	"fmt"
	"io"
	"net/http"
)

var client = &http.Client{Transport: &http.Transport{TLSClientConfig: &tls.Config{InsecureSkipVerify: true}}}

// Each caller posts itself: the nearest function of the program on the stack is the one credited.
// Not inlined (go:noinline): a function the compiler inlines has no frame of its own at run time, so
// its caller would be credited (what runs is what is seen).
//
//go:noinline
func pushOrder(i int) {
	r, err := client.Post("http://127.0.0.1:9161/orders", "application/json", bytes.NewBufferString(fmt.Sprintf(`{"order": %d}`, i)))
	drain(r, err)
}

//go:noinline
func postInvoice(i int) {
	r, err := client.Post("https://127.0.0.1:9162/invoices", "application/json", bytes.NewBufferString(fmt.Sprintf(`{"invoice": %d}`, i)))
	drain(r, err)
}

func drain(r *http.Response, err error) {
	if err != nil {
		panic(err)
	}
	io.Copy(io.Discard, r.Body)
	r.Body.Close()
}

func main() {
	for i := 0; i < 3; i++ {
		pushOrder(i)
	}
	for i := 0; i < 2; i++ {
		postInvoice(i)
	}
}
