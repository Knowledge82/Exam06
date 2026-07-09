#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>

int	g_next_client_id = 0;		// Счётчик для выдачи уникальных номеров клиентам.

int	g_client_id[FD_SETSIZE];	// Массив, где индексом является файловый дескриптор сокета (fd)
					// а значением — выданный ID.
char	*g_client_buffer[FD_SETSIZE];	// Массив строк. У каждого сокета (fd) свой персональный буфер,
				// куда мы дописываем приходящие «кусочки» данных, пока не встретим \n

fd_set	g_master_set;		// все активные fd. Никогда не трогается select()ом.
fd_set	g_read_set;		// рабочая временная копия набора, каждый раз перезаписывается select().

int	g_max_fd = 0;		// select() требует знать верхнюю границу fd для перебора.
				// Обновляем при каждом новом коннекте.

// Функция ищет \n в накопленном буфере клиента (*buf).
// модифицирует сами указатели, а не только содержимое.
int extract_message(char **buf, char **msg)
{
	char	*newbuf;
	int	i;

	*msg = 0;		//Инициализируем *msg = NULL. 
	if (*buf == 0)		//Если буфер пустой — нечего извлекать, выходим.
		return (0);
	i = 0;
	while ((*buf)[i])
	{
		if ((*buf)[i] == '\n') // Ищем первый \n в буфере.
		{
			// выделяет память через calloc под всё, что идет после \n
			newbuf = calloc(1, sizeof(*newbuf) * (strlen(*buf + i + 1) + 1));
			if (newbuf == 0)
				return (-1);
			strcpy(newbuf, *buf + i + 1);	// Копирует этот остаток в newbuf
			*msg = *buf;			// В *msg отдаёт старый буфер
			(*msg)[i + 1] = 0;//но обрезает его сразу после \n (ставит нуль-терминатор)
			*buf = newbuf;			// Перенаправляет указатель *buf на newbuf
				      		// (теперь там хранится только недочитанный остаток).
			return (1);			// строка успешно извлечена
		}
		i++;
	}
	return (0);
}

//Конкатенирует buf + add, освобождает старый buf, возвращает новую строку.
char *str_join(char *buf, char *add)
{
	char	*newbuf;
	int	len;

	if (buf == 0) // Если buf == NULL (первый recv от клиента)
		len = 0;
	else
		len = strlen(buf);
	newbuf = malloc(sizeof(*newbuf) * (len + strlen(add) + 1)); // аллокация под buf + add +'\0'
	if (newbuf == 0)
		return (0);
	newbuf[0] = 0;
	if (buf != 0)
		strcat(newbuf, buf);
	free(buf);
	strcat(newbuf, add);
	return (newbuf);
}

void	send_to_all(int except_fd, int listen_fd, char *msg)
{
	for (int fd = 0; fd <= g_max_fd; fd++)
		if (FD_ISSET(fd, &g_master_set) && fd != except_fd && fd != listen_fd)
			send(fd, msg, strlen(msg), 0);
}


int main(int argc, char **argv)
{
	// 1. Проверяем количество аргументов
	if (argc != 2)
	{
		write(2, "Wrong number of arguments\n", 26);
		exit(1);
	}

	// 2. Создаем серверный сокет
	int			listen_fd;
	struct sockaddr_in	servaddr; 

	listen_fd = socket(AF_INET, SOCK_STREAM, 0); 
	if (listen_fd == -1)
	{
		write(2, "Fatal error\n", 12);
		exit(1);
	} 
	
	bzero(&servaddr, sizeof(servaddr)); 

	// 3. Настраиваем адрес (берём порт из argv[1])
	servaddr.sin_family = AF_INET; 
	servaddr.sin_addr.s_addr = htonl(2130706433); //2130706433 = 0x7F000001 = 127.0.0.1
	servaddr.sin_port = htons(atoi(argv[1])); 

	// 4. Привязываем сокет к порту (bind)
	if ((bind(listen_fd, (const struct sockaddr *)&servaddr, sizeof(servaddr))) != 0)
	{ 
		write(2, "Fatal error\n", 12);
		exit(1);
	} 

	// 5. Переводим сокет в режим прослушивания (listen)
	if (listen(listen_fd, SOMAXCONN) != 0) // дефолтный реальный системный максимум на Linux
	{
		write(2, "Fatal error\n", 12);
		exit(1);
	}

	// 6. Инициализируем наш набор дескрипторов
	FD_ZERO(&g_master_set);			// очищаем мастер-сет
	FD_SET(listen_fd, &g_master_set);	// добавляем главный серверный сокет в набор
	g_max_fd = listen_fd;			// хранит самый большой номер файлового дескриптора
						// Сейчас самый большой (и единственный)—это listen_fd
						// select требует этот максимум для оптимизации работы
	
	// 7. main loop
	while (1)
	{
		// 7.1 создаём рабочий сет
		g_read_set = g_master_set; // Системный вызов select — "разрушающий".
					   // Когда он завершается, он стирает из переданного ему набора
					   // все дескрипторы, кроме тех, на которых реально
					   // появились данные.
		
		// 7.2 multiplex
		if (select(g_max_fd + 1, &g_read_set, NULL, NULL, NULL) < 0)
		{
			write(2, "Fatal error\n", 12);
			exit(1);
		}

		//  7.3 обходим все возможные дескрипторы
		for (int fd = 0; fd <= g_max_fd; fd++)
		{
			// a) проверяем fd на активность
			if (!FD_ISSET(fd, &g_read_set))	// "проснулся" ли этот fd после select? 
				continue;		// если нет - пропускаем и проверяем следующий

			// b) случай серверного сокета
			if (fd == listen_fd) // серверный сокет = новое подключение
			{
				// b.1 init
				struct sockaddr_in	cli; // структура с инфо клиента (IP и порт).
							     // нам это не нужно, но требует accept()
				socklen_t		len = sizeof(cli); // передаём как указатель,
							// accept() может изменить это значение если
							// реальная структура оказалась другого размера
							// Это называется value-result параметр.
				int			new_fd = accept(listen_fd, (struct sockaddr *)&cli, &len);
				if (new_fd < 0)
				{
					write(2, "Fatal error\n", 12);
					exit(1);
				}

				// b.2 Добавление в мастер-сет нового клиента
				FD_SET(new_fd, &g_master_set);//гарантирует что на следующей итерации
							      //select() будет мониторить этот fd.
				
				// b.3 check g_max_fd
				if (new_fd > g_max_fd)
					g_max_fd = new_fd;

				// b.4 register new client
				g_client_id[new_fd] = g_next_client_id++;
				g_client_buffer[new_fd] = NULL;

				// b.5 send
				char	buf[64];
				sprintf(buf, "server: client %d just arrived\n", g_client_id[new_fd]);
				send_to_all(new_fd, listen_fd, buf);
				
				break; // Мы только что изменили g_master_set и g_max_fd.
				      // Продолжать итерацию по старым данным — потенциально некорректно
			}
			else // c) случай клиентского сокета = данные или отключение
			{
				// c.1 init
				char	tmp[4096]; //типичный размер страницы памяти в Linux,
						   //а вообще пох
				int	n = recv(fd, tmp, sizeof(tmp) - 1, 0); // -1 под последний \0
									       // сами поставим
				// c.2 блок отключения
				if (n <= 0)
				{
					char	buf[64];
					sprintf(buf, "server: client %d just left\n", g_client_id[fd]);
					send_to_all(fd, listen_fd, buf);// оповещаем пока fd 
									// валиден и открыт
					free(g_client_buffer[fd]);	// освобождаем
					g_client_buffer[fd] = NULL;	// зануляем
					FD_CLR(fd, &g_master_set);	// убираем из мастер сета
					close(fd);
					
					break;
				}

				// c.3 блок получения данных
				else 
				{
					tmp[n] = '\0'; // n = количество прочитанных байт, значит
						       // tmp[n] - первый байт после прочитанного
					g_client_buffer[fd] = str_join(g_client_buffer[fd], tmp);
					if (!g_client_buffer[fd])
					{
						write(2, "Fatal error\n", 12);
						exit(1);
					}

					char	*msg;
					while (extract_message(&g_client_buffer[fd], &msg) == 1)
					{
						char	prefix[32];
						sprintf(prefix, "client %d: ", g_client_id[fd]);
						for (int i = 0; i <= g_max_fd; i++)
							if (FD_ISSET(i, &g_master_set) && i != fd && i != listen_fd)
							{
								send(i, prefix, strlen(prefix), 0);
								send(i, msg, strlen(msg), 0);
							}
						free(msg);
					}
				}
			}
		}
	}
}
