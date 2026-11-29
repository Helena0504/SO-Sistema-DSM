# Un nodo DSM ejecuta la aplicación Huffman dentro de su mismo proceso.
# Se incluye después de las reglas del adaptador inicial.
build/huffman_cluster: sistema/app/app2/huffman_cluster.cpp sistema/app/app2/Source_dsm.cpp sistema/app/app2/dsm_buffers.h $(HUFFMAN_C_OBJS) $(HTTP_OBJ)
	$(CXX) -std=c++11 -Wall -Wextra -pthread -Isistema/api -Isistema/global -Isistema/app/app2 -Isistema/app/demo_cluster sistema/app/app2/huffman_cluster.cpp sistema/app/app2/Source_dsm.cpp $(HUFFMAN_C_OBJS) $(HTTP_OBJ) -o $@
.PHONY: huffman-cluster
huffman-cluster: build/huffman_cluster
