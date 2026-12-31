-- --------------------------------------------------------
-- Host:                         127.0.0.1
-- Server version:               10.5.4-MariaDB-1:10.5.4+maria~focal - mariadb.org binary distribution
-- Server OS:                    debian-linux-gnu
-- HeidiSQL Version:             12.15.0.7171
-- --------------------------------------------------------

/*!40101 SET @OLD_CHARACTER_SET_CLIENT=@@CHARACTER_SET_CLIENT */;
/*!40101 SET NAMES utf8 */;
/*!50503 SET NAMES utf8mb4 */;
/*!40103 SET @OLD_TIME_ZONE=@@TIME_ZONE */;
/*!40103 SET TIME_ZONE='+00:00' */;
/*!40014 SET @OLD_FOREIGN_KEY_CHECKS=@@FOREIGN_KEY_CHECKS, FOREIGN_KEY_CHECKS=0 */;
/*!40101 SET @OLD_SQL_MODE=@@SQL_MODE, SQL_MODE='NO_AUTO_VALUE_ON_ZERO' */;
/*!40111 SET @OLD_SQL_NOTES=@@SQL_NOTES, SQL_NOTES=0 */;


-- Dumping database structure for peq
CREATE DATABASE IF NOT EXISTS `peq` /*!40100 DEFAULT CHARACTER SET utf8mb4 */;
USE `peq`;

-- Dumping structure for table peq.item_tier_modifiers
DROP TABLE IF EXISTS `item_tier_modifiers`;
CREATE TABLE IF NOT EXISTS `item_tier_modifiers` (
  `template_group` varchar(32) NOT NULL,
  `tier_id` tinyint(3) unsigned NOT NULL,
  `stat` varchar(16) NOT NULL,
  `multiplier_bp` int(11) NOT NULL,
  PRIMARY KEY (`template_group`,`tier_id`,`stat`) USING BTREE,
  KEY `ix_item_tier_modifiers_tier_id` (`tier_id`) USING BTREE
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

-- Dumping data for table peq.item_tier_modifiers: 82 rows
INSERT INTO `item_tier_modifiers` (`template_group`, `tier_id`, `stat`, `multiplier_bp`) VALUES
    ('armor', 1, 'AStr', 15000),
    ('armor', 2, 'AStr', 20000),
    ('armor', 1, 'AAgi', 15000),
    ('armor', 2, 'AAgi', 20000),
    ('armor', 1, 'ACha', 15000),
    ('armor', 2, 'ACha', 20000),
    ('armor', 1, 'ADex', 15000),
    ('armor', 2, 'ADex', 20000),
    ('armor', 1, 'ASta', 15000),
    ('armor', 2, 'ASta', 20000),
    ('armor', 1, 'AInt', 15000),
    ('armor', 2, 'AInt', 20000),
    ('armor', 1, 'AWis', 15000),
    ('armor', 2, 'AWis', 20000),
    ('armor', 1, 'AC', 12500),
    ('armor', 2, 'AC', 15000),
    ('armor', 1, 'HP', 15000),
    ('armor', 2, 'HP', 20000),
    ('armor', 1, 'Mana', 15000),
    ('armor', 2, 'Mana', 20000),
    ('jewelry', 1, 'AStr', 15000),
    ('jewelry', 2, 'AStr', 20000),
    ('jewelry', 1, 'AAgi', 15000),
    ('jewelry', 2, 'AAgi', 20000),
    ('jewelry', 1, 'ACha', 15000),
    ('jewelry', 2, 'ACha', 20000),
    ('jewelry', 1, 'ADex', 15000),
    ('jewelry', 2, 'ADex', 20000),
    ('jewelry', 1, 'ASta', 15000),
    ('jewelry', 2, 'ASta', 20000),
    ('jewelry', 1, 'AInt', 15000),
    ('jewelry', 2, 'AInt', 20000),
    ('jewelry', 1, 'AWis', 15000),
    ('jewelry', 2, 'AWis', 20000),
    ('jewelry', 1, 'AC', 12500),
    ('jewelry', 2, 'AC', 15000),
    ('jewelry', 1, 'HP', 15000),
    ('jewelry', 2, 'HP', 20000),
    ('jewelry', 1, 'Mana', 15000),
    ('jewelry', 2, 'Mana', 20000),
    ('shield', 1, 'AStr', 15000),
    ('shield', 2, 'AStr', 20000),
    ('shield', 1, 'AAgi', 15000),
    ('shield', 2, 'AAgi', 20000),
    ('shield', 1, 'ACha', 15000),
    ('shield', 2, 'ACha', 20000),
    ('shield', 1, 'ADex', 15000),
    ('shield', 2, 'ADex', 20000),
    ('shield', 1, 'ASta', 15000),
    ('shield', 2, 'ASta', 20000),
    ('shield', 1, 'AInt', 15000),
    ('shield', 2, 'AInt', 20000),
    ('shield', 1, 'AWis', 15000),
    ('shield', 2, 'AWis', 20000),
    ('shield', 1, 'AC', 15000),
    ('shield', 2, 'AC', 20000),
    ('shield', 1, 'HP', 15000),
    ('shield', 2, 'HP', 20000),
    ('shield', 1, 'Mana', 15000),
    ('shield', 2, 'Mana', 20000),
    ('weapon', 1, 'AStr', 15000),
    ('weapon', 2, 'AStr', 20000),
    ('weapon', 1, 'AAgi', 15000),
    ('weapon', 2, 'AAgi', 20000),
    ('weapon', 1, 'ACha', 15000),
    ('weapon', 2, 'ACha', 20000),
    ('weapon', 1, 'ADex', 15000),
    ('weapon', 2, 'ADex', 20000),
    ('weapon', 1, 'ASta', 15000),
    ('weapon', 2, 'ASta', 20000),
    ('weapon', 1, 'AInt', 15000),
    ('weapon', 2, 'AInt', 20000),
    ('weapon', 1, 'AWis', 15000),
    ('weapon', 2, 'AWis', 20000),
    ('weapon', 1, 'AC', 12500),
    ('weapon', 2, 'AC', 15000),
    ('weapon', 1, 'HP', 15000),
    ('weapon', 2, 'HP', 20000),
    ('weapon', 1, 'Mana', 15000),
    ('weapon', 2, 'Mana', 20000),
	('weapon', 1, 'Damage', 15000),
	('weapon', 2, 'Damage', 20000);

/*!40103 SET TIME_ZONE=IFNULL(@OLD_TIME_ZONE, 'system') */;
/*!40101 SET SQL_MODE=IFNULL(@OLD_SQL_MODE, '') */;
/*!40014 SET FOREIGN_KEY_CHECKS=IFNULL(@OLD_FOREIGN_KEY_CHECKS, 1) */;
/*!40101 SET CHARACTER_SET_CLIENT=@OLD_CHARACTER_SET_CLIENT */;
/*!40111 SET SQL_NOTES=IFNULL(@OLD_SQL_NOTES, 1) */;
