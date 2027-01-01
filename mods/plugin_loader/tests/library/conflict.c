#if defined(DATA_ENTRY)
int tuff_plugin_query_v1 = 42;
#elif defined(UNRESOLVED)
extern void missing_plugin_symbol(void);
void invoke(void) { missing_plugin_symbol(); }
#else
void unrelated(void) {}
#endif
