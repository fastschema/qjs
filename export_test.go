package qjs

// RegistryLen returns the number of Go values that scripts can use.
func (r *Runtime) RegistryLen() int {
	return r.registry.Len()
}
