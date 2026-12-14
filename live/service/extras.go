package main

import (
	"context"
	"flag"
)

// Hooks for the parts added later (practice versions, recording, jobs).
func registerServeExtras(fs *flag.FlagSet) {}

func startServeExtras(ctx context.Context, f serveFlags, svc *Service, lib *Library, eng *EngineClient) error {
	return nil
}
